# net/rtc/ · TiRTC 隔离与官方包来源

TiRTC SDK 只用官方发布的文件，原样使用：不改、不私下重新打包、仓库里不放任何 TiRTC 库文件。官方来源两种：TiRTC 官网发布站上的包，以及官方 ESP-IDF 组件仓（tangeai/tirtc-esp-component）固定提交里的库和头文件。

| 文件 | 作用 |
|---|---|
| `sources.json` | 官方来源清单：`packages` 是官网发布站上的包（路径、SHA-256）；`components` 是官方组件仓固定提交里的文件（完整提交号、每个文件的路径和 SHA-256、官方契约里的 ABI 尺寸）；官网还没有包的芯片写在 `missing` 里 |
| `include/xiaotai/net_rtc.h` | 查询本次构建链接的是哪个官网包 |
| `tirtc/` | TiRTC 后端（组件 `xiaotai_rtc_tirtc`），全仓唯一引用 TiRTC 头文件的地方，见 [tirtc/README.md](tirtc/README.md) |
| `host/rtc_stub.c` | 没有 TiRTC 的构建（主机、官网暂无包的芯片）用的桩，如实返回 `XIAOTAI_ERR_NOT_SUPPORTED` |
| `include/xiaotai/rtc_backend.h` | RTC 后端操作契约：能力、启动参数、连接句柄、帧、上行回调和下行操作表；可选的 `poll` 让排队的后端在拥有者任务上交付收到的帧（会话核心的 `xiaotai_rtc_session_poll()`）；纯 C11，不含 TiRTC、ESP、FreeRTOS 头。L2 只看这份契约；视频帧带编码 `codec`（`XIAOTAI_RTC_VIDEO_H264` 的 Annex-B 访问单元或 `XIAOTAI_RTC_VIDEO_MJPEG` 的整张 JPEG）和关键帧标志，能力表 `video_codecs` 按位列出后端能发的编码；关键帧请求双向走（能力 `key_requests`）：可选下行 `request_key` 请对端出关键帧，上行 `on_key_request` 报对端要关键帧，会话核心只在通话中交出 `XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST`（带流号）并计入、计出，`xiaotai_rtc_session_request_key()` 在不支持的后端上回 `NOT_SUPPORTED` |
| `include/xiaotai/rtc_session.h`、`src/rtc_session.c` | 会话核心：空闲、启动中、就绪、呼叫中、通话中、挂断中、停止中七个状态，挂断撤回未应答的呼叫（后端支持时）或等结果再释放，迟到的应答和不属于本次呼叫的回调计数后释放，栈自己停了就结束通话回到空闲 |
| `include/xiaotai/rtc_loopback.h`、`src/rtc_loopback.c` | 回环后端：不联网，拨号由设备内的对端应答，发出的帧原样收回；测试可以压住应答或关闭再放行、让对端挂断，或打开 `defer_frames` 让帧排进 4 格队列、等 `poll` 才交付（满了回 `BUSY`，连接断开时丢弃并计数），走到真栈异步才会到的状态。Windows 样例和板子开机自测的通话都走它；视频支持 H.264 与 MJPEG，延迟交付的帧最多 320 字节；对端就是本机，请求关键帧原样折回成“对端要关键帧”，测试还可用 `xiaotai_rtc_loopback_peer_request_key()` 让对端自己要 |
| `tests/rtc_session_test.c` | 假后端驱动完整状态机：正常一通、拒接、超时、对端挂断、呼叫中挂断（能撤回与不能撤回）、迟到应答、栈自行停止、各状态下的非法调用 |
| `tests/rtc_loopback_test.c` | 回环后端：应答与关闭的压住和放行、对端挂断、拒接，延迟帧的排队、`poll` 交付、队列满 `BUSY`、挂断丢弃；视频：H.264 与 MJPEG 按编码和关键帧标志原样收回（4 KB 内联），无编码与未知编码不支持，延迟模式超过 320 字节拒收；关键帧请求：本机请求折回、对端主动请求，各按流号计数，未通话时拒、对端要不了 |

工具：`tools/tirtc_sources.py`。

```bash
python3 tools/tirtc_sources.py check                         # 清单规则，且 net/rtc/ 里没有二进制
python3 tools/tirtc_sources.py find esp32s3 6.0.3            # 某芯片和 ESP-IDF 版本对应的官网包
python3 tools/tirtc_sources.py fetch esp32s3-idf6.0          # 下载到 git 忽略的 tirtc-sdk/ 并校验哈希
python3 tools/tirtc_sources.py verify esp32s3-idf6.0 包.tgz  # 自己下载的包核对哈希
python3 tools/tirtc_sources.py fetch esp32p4-idf6.1          # 官方组件仓文件取到 tirtc-sdk/esp32p4-idf6.1/ 并逐个核对
python3 tools/tirtc_sources.py fetch esp32s31-idf6.1         # 同上，ESP32-S31
python3 tools/tirtc_sources.py fetch esp32s3-idf6.1          # 同上，ESP32-S3（Xtensa，picolibc）
python3 tools/tirtc_sources.py fetch esp32c3-idf6.1          # 同上，ESP32-C3（没有外部内存，picolibc）
python3 tools/tirtc_sources.py fetch esp32c6-idf6.1          # 同上，ESP32-C6（没有外部内存，newlib）
```

规则：

- 只收官网发布站上的包（地址是 `sources.json` 的 `release` 加包路径）和官方组件仓固定提交里的文件（`component` 加完整提交号）；不收本地自编、他人转发的包。
- 哈希不一致就不用，下载工具会删掉这次下载。
- 需要改 SDK 时，以开发者身份向 SDK 发布方提需求，等官网发布新版本后再改清单。

## 现状

- 官网包：ESP32-S3、ESP32-P4 的 TiRTC 2.6.3（ESP-IDF 6.0.3、5.5.x 两条线）。
- 官方组件仓：ESP32-P4 的 TiRTC 2.6.3（ESP-IDF 6.1.0），组件仓提交 b17179ae，库 SHA-256 `b2340c66…`，官方契约标为可量产。
- 官方组件仓：ESP32-S31 的 TiRTC 2.6.3（ESP-IDF 6.1.0），同一提交 b17179ae，库 SHA-256 `223ca3a6…`，按 picolibc、1000 Hz 编（`StaticTask_t` 100 字节），官方契约标为可量产。
- 官方组件仓：ESP32-C3、ESP32-C6 的 TiRTC 2.6.3（ESP-IDF 6.1.0），同一提交 b17179ae，按 1000 Hz 编，官方契约标为可量产。C3 的库 SHA-256 `0b4edae6…`，按 picolibc 编（`StaticTask_t` 96 字节）；C6 的库 SHA-256 `a659d606…`，按 newlib 编（`StaticTask_t` 336 字节）。
- 缺口：无（`missing` 为空）。官网发布站仍没有 ESP32-S31、ESP32-C3、ESP32-C6 的包，这三颗只从官方组件仓取。
- 后端契约与会话核心已在（主机测试 `net_rtc_session`；微雪 P4 基础版开机用板上回环后端跑一通完整呼叫）。
- TiRTC 后端已在 `tirtc/`：主机上用薄假包测试；微雪 P4 与 ESP32-S31 Mosaico 都有默认关闭的 TiRTC 构建开关，打开后链接官方组件仓的 ESP-IDF 6.1 库。后端契约多了可选的服务能力（`caps.services`）：`connect_service`（`TiRtcWhipConnect`，按服务描述和 bearer 令牌连 AI）、命令通道 `command` / `on_command`（命令走自己的环，单条最长 2 KB，缓冲在启动时从大块内存取）、`subscribe_audio`；启动顺序按已部署固件：连接数、`TiRtcInit`、JitterBuffer、入口、密钥、client id（字符串带结尾 0）、`TiRtcStart`。可选 `accept_inbound` 把对端打进来的连接经 `on_inbound` 交给上层（本机主叫、被叫接听后连回本机）。微雪 P4 已用它在预发环境跑通真实 AI 对话、对讲房间和与 2.x 设备的双向互呼。
- 官方 2.6.3 没有 `TiRtcEnableAudioJitterBuffer`：后端按弱引用调用，包里有才调；需要 SDK 发布方在新版本里提供。
