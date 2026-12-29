# TiRTC 接口调用与模块流程

以下顺序对应本版 `hm/runtime/tirtc_runtime.c` 与各业务服务，适合定位「平台已在线但没有声音或画面」的问题。业务代码通过统一运行时申请连接、注册回调并发送数据。新增功能请复用同一运行时，避免在新页面里再启动一套 SDK。

<a id="start"></a>
## 1. 从设备身份到 SDK 就绪

| 顺序 | 接口或动作 | 成功条件 |
| --- | --- | --- |
| 1 | `demo_binding_get_tirtc_identity` | 有可用的设备身份和稳定的客户端标识，网络条件就绪 |
| 2 | `TiRtcSetOption(TIRTC_OPT_MAX_SEND_BUFFER, …)` | 本版需要设置发送缓冲时先于 `TiRtcInit` 调用，检查返回值 |
| 3 | `TiRtcInit()` | 初始化成功，再继续设置连接和网络选项 |
| 4 | `TiRtcSetOption(...)` | 按本版配置设置连接数、网络类型、适用的服务选项、设备密钥及客户端 ID |
| 5 | `TiRtcStart(device_id, &callbacks)` | 返回成功表示启动请求已提交，回调表保持有效 |
| 6 | `TIRTC_EVENT_SYS_STARTED` | 运行时确认启动事件，业务再检查 `demo_tirtc_is_ready()` |

输入字符串按接口约定提供字节长度。预分配和平台动态绑定的差别见[设备身份](TiRTC设备ID获取与绑定流程.md#provisioning)。参数或身份失败时要保留错误阶段，避免重复启动多个实例。参考 [TiRTC 官方开发流程](https://docs.tange.ai/products/tirtc/guides/development-overview.html)与[连接设备](https://docs.tange.ai/products/tirtc/guides/connection.html)。

<a id="sessions"></a>
## 2. 区分连接来源和资源归属

| 业务 | 进入路径 | 主要模块 |
| --- | --- | --- |
| AI 全双工 | 获取服务侧会话参数，经 `demo_tirtc_whip_connect` 建连 | `hm/ai/tirtc_ai.c` |
| 微信音视频 | 邀请或接听完成后按微信路径建立 WHIP 连接 | `hm/calls/tirtc_calls.c` |
| 设备互呼 | 通话信令确认后经 `demo_tirtc_connect` 建连，检查媒体协商 | `hm/calls/` |
| 多人对讲 | 取房间连接凭据，按房间身份建立 WHIP 连接 | `hm/group/tirtc_group.c` |
| 网页实时查看 | 处理传入的查看会话及音视频订阅，受页面和本地开关限制 | `hm/remote/tirtc_remote.c` |
| 录音笔 | 独占本地录音资源，保存后经 HTTPS 上传 | `hm/recorder/` |

运行时用 `owner` 区分业务，使用 `generation` 区分同类业务的不同轮次。二者都匹配后再访问连接或缓冲。例如上一通微信的迟到回调，不应关闭刚接通的新一轮微信通话。

```text
用户或远端发起请求
  → 检查权限、页面与冲突 → 分配本次会话
  → 建连或接收入站连接 → 完成订阅和媒体准备
  → 收发音频与视频 → 请求结束 → 停止提交、释放媒体
  → 断开连接并清理回调状态 → 后续业务可进入
```

## 3. 对应 SDK 调用

| 业务侧封装 | SDK 入口 | 使用要点 |
| --- | --- | --- |
| `demo_tirtc_connect` | `TiRtcConnect` | 设备连接，保留异步调用期间使用的输入和回调上下文 |
| `demo_tirtc_whip_connect` | `TiRtcWhipConnect` | 依赖业务服务提供的连接参数，回调可能很快到达 |
| `demo_tirtc_send_command` | `TiRtcSendCommand` | 控制消息和媒体分开处理 |
| `demo_tirtc_send_audio` | `TiRtcSendAudioStream` | 填入当前会话协商的流号、媒体类型、时戳、长度及音频标志 |
| `demo_tirtc_send_video` | `TiRtcSendVideoStream` | 只提交有效 JPEG，记录字节数、返回值和提交间隔 |
| `demo_tirtc_subscribe_audio` | `TiRtcSubscribeAudio` | 接收前按对端流号订阅，不要把本端发送流号套用到所有接收方向 |
| `demo_tirtc_subscribe_video` / `demo_tirtc_unsubscribe_video` | `TiRtcSubscribeVideo` / `TiRtcUnsubscribeVideo` | 订阅、暂停或恢复远端视频，处理会话变化 |
| `demo_tirtc_disconnect` | `TiRtcDisconnect` | 断开当前连接，核对结束事件和资源归属 |

设备向 SDK 提交成功、链路送达、手机解码和板端实际刷屏是不同指标。新功能的回调只应完成必要的校验、复制或入队。不要在回调里等待 LCD、长时网络请求或文件保存。

<a id="stop"></a>
## 4. 结束与重连

- **一通电话结束**时停止旧会话的新媒体提交，释放麦克风、扬声器和相机资源，走当前连接的断开流程。正式 MQTT 与 SDK 可继续在线，以便接下一通。
- **SDK 整体停止**时由运行时统一处理连接与回调清理，再调用 `TiRtcStop` 和 `TiRtcUninit`。回调异步到达，不能仅凭函数返回就复用所有旧内存。
- **网络断开再恢复**时分别检查身份、正式 MQTT、SDK 就绪、当前会话及媒体资源。将「可以重新呼叫」与「旧通话自动续接」分别验收。

## 5. 静态库替换时的检查点

合宙版固定 `TiRTC 2.6.3 mini`，目标为 Cortex-M3、Thumb、软件浮点、短枚举。当前 32 位端口检查 `sizeof(TIRTCFRAMEINFO) == 12`、`sizeof(TIRTCCALLBACKS) == 60`。更换库时要同时核对 SDK 头文件、结构体布局、调用约定和回调签名，再做连接、音视频和反复退出回归。不要删除 ABI 断言来强行链接。

[媒体参数表](音视频与回声消除.md) · [平台与运行时](模块/平台与运行时.md) · [故障排查](故障排查.md) · [文档目录](README.md)
