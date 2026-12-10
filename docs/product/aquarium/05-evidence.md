# 固定提交代码证据

> 当前首版已经转为仅本地开发的一对一访问；以下保留长期设计与历史调查基线。实际已实现范围、运行命令、协议差异及未验证项以 [当前首版](11-local-mvp.md) 为准；多人/图片包不在本轮实现，未提交或部署。

调查日期：2026-12-06。F=固件 `b7ded74902cba660f9178838ffcee358a974cce2`；S=官方服务端 `3338823451ca380c613a00aa8e93b22658ce533f`。链接固定到提交，行号为快照实际查得。

| ID | 代码与定位 | 说明 |
|---|---|---|
| F1 平台和产品边界 | [ARCHITECTURE.md:23](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/ARCHITECTURE.md#L23) | product/platform/board/firmware分层，独立SDK工程 |
| F2 共享产品模块 | [product/README.md:6](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/product/README.md#L6) | runtime、call、contacts、room等已存在；无社区app注册表 |
| F3 构建参数 | [tools/build.py:66](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/tools/build.py#L66) | 已有board/variant/dry-run，没有--apps/--product |
| F4 当前产品静态依赖 | [platforms/esp-idf/main/CMakeLists.txt:3](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/esp-idf/main/CMakeLists.txt#L3) | 组合根固定依赖starter_runtime/media/voice等，需要构建图裁剪 |
| F5 H5四路与权限 | [platforms/common/tirtc/h5_fanout_api.h:7](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/common/tirtc/h5_fanout_api.h#L7) | 4为H5查看者预算，非鱼缸参与设备数 |
| F5b H5单talkback者 | [platforms/common/tirtc/h5_fanout_impl.h:232](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/common/tirtc/h5_fanout_impl.h#L232) | 仅primary音频与命令进入原处理，不是多人混音 |
| F5c ESP连接预算 | [platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c:816](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c#L816) | 配置SDK最大4条；Room单连接内成员数不是此值 |
| F5d Beken连接预算 | [platforms/beken/runtime/src/xiaotai_app.c:3878](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/beken/runtime/src/xiaotai_app.c#L3878) | Beken启动配置4条RTC连接预算，不是四台Room实测 |
| F6 SDK链路模式 | [platforms/beken/third_party/tirtc/include/tirtc/tgtrp.h:43](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/beken/third_party/tirtc/include/tirtc/tgtrp.h#L43) | 默认允许P2P并保留TURN fallback；并非必然直连 |
| F7 SDK命令与消息 | [platforms/beken/third_party/tirtc/include/tirtc/tiRTC.h:694](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/beken/third_party/tirtc/include/tirtc/tiRTC.h#L694) | MESSAGE媒体可发送；长度字段与返回值不是Room广播契约 |
| F7b SDK命令接收 | [platforms/beken/third_party/tirtc/include/tirtc/tiRTC.h:748](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/beken/third_party/tirtc/include/tirtc/tiRTC.h#L748) | on_command收发；开发者需避开保留范围 |
| F8 ESP data派发 | [platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c:516](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c#L516) | 核对连接/generation后传handlers，尚不是通用多app路由 |
| F8b Beken data派发 | [platforms/beken/runtime/src/xiaotai_tirtc.c:1086](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/beken/runtime/src/xiaotai_tirtc.c#L1086) | 平台保留自己的连接与命令路径 |
| F8c P4消息发送 | [firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/main/protocols/tirtc/tirtc_commands.c:1089](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/main/protocols/tirtc/tirtc_commands.c#L1089) | 包装TiRtcSendMessageStream，使用当前active连接 |
| F9 已有房间端口 | [product/include/xiaotai_room.h:76](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/product/include/xiaotai_room.h#L76) | service/transport/uplink端口，避免鱼缸直接依赖SDK |
| F10 room入房音频 | [product/src/xiaotai_room.c:448](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/product/src/xiaotai_room.c#L448) | 0x2200 join_room，G711A 8k单声道协商 |
| F11 本地PTT与麦状态 | [product/src/xiaotai_room.c:221](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/product/src/xiaotai_room.c#L221) | 先本地set_uplink_enabled再set_mic_state；远端事件不能代表开本地麦 |
| F11b ESP本地按键门控 | [platforms/esp-idf/components/starter_runtime/src/starter_runtime.c:3918](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/esp-idf/components/starter_runtime/src/starter_runtime.c#L3918) | 松键关上行不等于挂断，按下要求本机pressed状态 |
| F12 Beken room接入 | [platforms/beken/runtime/src/xiaotai_app.c:2073](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/beken/runtime/src/xiaotai_app.c#L2073) | 通过xiaotai_tirtc_room_connect；已有room adapter |
| F13 已有AEC | [platforms/esp-idf/components/starter_media_common/src/starter_aec.c:61](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/esp-idf/components/starter_media_common/src/starter_aec.c#L61) | 独立AEC模块不等于已验证四人全双工 |
| F13b Beken单解码器 | [platforms/beken/runtime/src/xiaotai_audio.c:116](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/beken/runtime/src/xiaotai_audio.c#L116) | 本地单解码器；铃声mix不能当多远端混音器 |
| F14 P4资源与队列 | [firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/main/protocols/tirtc/tirtc_session_options.h:28](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/main/protocols/tirtc/tirtc_session_options.h#L28) | 2MiB预算，非单包上限或每连接固定成本 |
| F14b S3 RTC任务栈 | [platforms/esp-idf/components/tirtc_sdk/src/tirtc_task_stack_policy.c:11](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/esp-idf/components/tirtc_sdk/src/tirtc_task_stack_policy.c#L11) | RTC线程最小24KiB，仍需高水位实测 |
| F15 房间媒体参数 | [product/src/xiaotai_media_contract.c:71](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/product/src/xiaotai_media_contract.c#L71) | 8k/320 samples条目需核对实际包周期；无视频 |
| F16 背压与发送成功含义 | [platforms/beken/third_party/tirtc/include/tirtc/tgtrp.h:743](https://github.com/tangeai/xiaotai/blob/b7ded74902cba660f9178838ffcee358a974cce2/platforms/beken/third_party/tirtc/include/tirtc/tgtrp.h#L743) | 本地接受不等于送达；存在缓冲/分片限制但无统一应用最大包数值 |
| S1 服务端好友请求 | [thing-connect/call-server/handler/contact_device.go:104](https://github.com/tangeai/xiaotai-server/blob/3338823451ca380c613a00aa8e93b22658ce533f/thing-connect/call-server/handler/contact_device.go#L104) | 同账户auto-link，跨账户请求/容量/通知 |
| S2 好友回应和权限 | [thing-connect/call-server/handler/contact.go:272](https://github.com/tangeai/xiaotai-server/blob/3338823451ca380c613a00aa8e93b22658ce533f/thing-connect/call-server/handler/contact.go#L272) | 事务、设备锁、对方待处理请求、接受数量约束 |
| S3 普通呼叫权限 | [thing-connect/call-server/handler/call.go:20](https://github.com/tangeai/xiaotai-server/blob/3338823451ca380c613a00aa8e93b22658ce533f/thing-connect/call-server/handler/call.go#L20) | 去重targets、accepted好友与在线检查 |
| S3b 普通呼叫唯一胜者 | [thing-connect/internal/call/room_transitions.lua:59](https://github.com/tangeai/xiaotai-server/blob/3338823451ca380c613a00aa8e93b22658ce533f/thing-connect/internal/call/room_transitions.lua#L59) | answered_by唯一；其他被叫accepted_by_other取消 |
| S4 设备/用户鉴权路由 | [thing-connect/call-server/handler/server.go:63](https://github.com/tangeai/xiaotai-server/blob/3338823451ca380c613a00aa8e93b22658ce533f/thing-connect/call-server/handler/server.go#L63) | 设备JWT与用户JWT分别注册，group另有入口 |
| S5 多人房间HTTP入口 | [thing-connect/call-server/handler/intercom.go:20](https://github.com/tangeai/xiaotai-server/blob/3338823451ca380c613a00aa8e93b22658ce533f/thing-connect/call-server/handler/intercom.go#L20) | group web/device入口、assignment/connect-token/presence/create/join/leave |
| S6 多人房间策略 | [thing-connect/internal/room/room.go:41](https://github.com/tangeai/xiaotai-server/blob/3338823451ca380c613a00aa8e93b22658ce533f/thing-connect/internal/room/room.go#L41) | 默认100，1–100，lease45s heartbeat15s；非硬件实测上限 |
| S7 group准入规则 | [thing-connect/internal/room/room.go:206](https://github.com/tangeai/xiaotai-server/blob/3338823451ca380c613a00aa8e93b22658ce533f/thing-connect/internal/room/room.go#L206) | 设备归属、房号密码、事务容量；没有好友与房主批准规则 |
| S8 connecting预占 | [thing-connect/internal/room/room.go:490](https://github.com/tangeai/xiaotai-server/blob/3338823451ca380c613a00aa8e93b22658ce533f/thing-connect/internal/room/room.go#L490) | 事务预占后才发token；失败清理与发token后再验代次 |
| S9 已有Room混音说明 | [thing-connect/device-room.md:3](https://github.com/tangeai/xiaotai-server/blob/3338823451ca380c613a00aa8e93b22658ce533f/thing-connect/device-room.md#L3) | 现有控制面与TiRTC Room职责、默认收听/PTT；运行质量仍待验证 |
| S10 Room token来源 | [thing-connect/internal/tirtcapi/room.go:26](https://github.com/tangeai/xiaotai-server/blob/3338823451ca380c613a00aa8e93b22658ce533f/thing-connect/internal/tirtcapi/room.go#L26) | 外部/v1/token/room取得peer/token，无本地RTC媒体转发实现 |

## 结论的证据边界

- 已存在的测试文件如 `product/tests/test_room.c`、`test_room_resilience.c`、`tools/tests/test_h5_four_viewers.py`、服务端 `thing-connect/tests/call_integration_test.go` 证明有对应回归入口；原只读调查未运行这些测试，本次文档接入的主机检查另见PR记录，不能将其当作鱼缸实板/传输验证。
- 未在所读源码中找到社区应用manifest/注册表/编译选择，已有产品模块静态组合；拟议apps目录和命令是新增设计。
- SDK头文件与预编译库的接口不能证明内部排序、可靠送达、最大应用消息或每连接真实RAM。统一最大包/顺序保证需供应方契约与探针补足。`TEST_MAX_CONNECTIONS 5`是头文件测试示例，不可作为硬件上限证据。
- 现有多人对讲控制面有容量及connecting预占；单房默认100不是MCU同时连接100个peer。本设计Room拓扑每台只连媒体服务一次。
- Room公开信令文档见研究页，未列自定义app-data广播；本仓库不包含TiRTC Room媒体服务实现。未找到不是证明底层绝对不支持，必须先查清。
- 没有读取真实token/key/数据库/生产配置；只读源码里出现的密钥字段名不是凭据。
