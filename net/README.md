# net/ · L3 通信网络层

先读：[边界文档](../docs/architecture/03-L3通信网络层边界.md) · 检查：[layer-l3-net](../skills/layer-l3-net/SKILL.md) · [分层协作框架](../docs/framework/分层目录与Agent-Skill协作框架.md)

| 项 | 内容 |
|---|---|
| 放什么 | HTTP、WebSocket、MQTT 的统一读写操作与协议逻辑；`<平台>/` 放按芯片的实现；`rtc/` 放 RTC 契约、会话核心与官方包来源清单，`rtc/tirtc/` 放 TiRTC 后端；媒体处理。 |
| 不放什么 | 改动或私下打包 TiRTC、让 TiRTC 头文件流出 `rtc/tirtc/`、替上层做业务决定。 |
| 可以依赖 | L4 采播接口、L5 移植壳、公共能力；按平台实现可用原厂网络栈。 |
| 2.x 迁移来源 | `platforms/common/tirtc/`；`platforms/<平台>/` 中的平台客户端、网络管理、TiRTC 接入；`platforms/<平台>/third_party/tirtc/`。 |
| 修改权限 | 统一接口与 `rtc/` 受保护；`<平台>/` 实现为适配层。 |

本目录是 3.0 的目标位置。2.x 代码按层用轻 PR 逐步迁入，每次只搬一块、行为不变。

**给本层 Agent**：开工前读上面的边界文档和检查 Skill；只改本目录及其测试；需要别层提供新接口时，按协作框架写跨层接口变更单，不直接改别层。

## 现状

- 已迁入：2.x ESP-IDF SDK 的网络引擎（链路状态机与重试、凭据与历史、配网页与强制门户、维护闸门、诊断），`src/` 跨平台，`esp-idf/` 是 ESP-IDF 实现，`host/` 是主机实现。依赖只向下：`hal`、`common`（framework、eventlog、at）、`port`。
- 服务发现（`discovery/`，组件 `xiaotai_discovery`，`xiaotai/discovery.h`）：从 2.x 平台引擎迁入的地址准入（部署固件 HTTP 客户端严格解析器的语法加项目策略，http(s) 写回 http://）、发现地址（内置地址或覆写的根地址加 `/services`，覆写地址不合格时直接拒绝、不回退）、发现文档（`<名字>-srv` 成员，必需服务缺失或地址被拒就报错），以及经端口 HTTP 客户端的一次 GET。纯 C11，只用端口和 `common/json`。主机测试 `endpoint_url`（2.x 用例逐条保留）、`discovery`（正常解析、坏 JSON、缺字段、超时、错误状态码、重定向、超长响应、默认与覆写地址）。
- 主机测试：`tests/` 是跨平台单元的测试；`esp-idf/tests/` 用 `*_idf/` 下的桩头文件在主机上编译 ESP-IDF 实现（Wi-Fi 驱动、配网服务、路径追踪）。产品胶水测试依赖 2.x 的产品选择脚本，留在 2.x，等产品选择迁入 3.0 再搬。
- 维护闸门：`net_gate` 原先偶发失败。原因：`xiaotai_net_maintenance_end()` 释放租约后，工作任务要写一次历史，写的时候 `config_ops` 非零，这时 `xiaotai_net_maintenance_begin()` 按 `xiaotai/net.h` 的约定立即返回 `INVALID_STATE`、不等待；测试在释放后马上再申请，和这次写入抢时间。产品行为符合约定，错在测试的假设。修法：测试释放后先等工作任务空闲（`xiaotai_net_host_sync`）再申请；新增 `net_gate_flush_window` 把写入卡在中间，确定性地验证“写入期间拒绝、写完能拿到新票据、旧票据释放无效”，循环 50 轮。
- 只读导入：`xiaotai_net_config_t.import_space` 指一个命名空间，引擎在自己没存网络时按记录格式只读其中的凭据，从不写、擦或提交它；自己要写的一律进 `space`。微雪 P4 基础版用它读 2.x 的 `wifi_cfg`，自己只写 `xiaotai_net`。主机测试 `net_store_import`。
- 协处理器升级命令（`AT+COMPANION UPDATE`）要用端口的 HTTP 客户端，编译选项 `XIAOTAI_NET_COMPANION_UPDATE`，默认开。ESP-IDF 端口已有 HTTP（`port/esp-idf/http.c`），P4 基础版也开着。
- 日志不带地址：联网成功默认只打印“拿到 IPv4/IPv6 地址”和代次，地址和信道降到调试级；ESP-IDF 自带的 IP 事件处理会在信息级打印地址、掩码和网关，`CMakeLists.txt` 把那一个源文件压到警告级。主机测试 `net_link_reconnect` 走一遍“连上、掉线、重试、再连上”，核对状态、失败计数、事件和日志里没有地址。
- 信令与在线（`signaling/`，组件 `xiaotai_signaling`）：`xiaotai/signal_scan.h` 是从 2.x 平台迁入的流式信令信封分类器（顶层对象、第一个 `type` 是字符串、是否 `unbind`，分片任意切、不留载荷），行为不变；`xiaotai/presence.h` 在端口 MQTT 客户端上做设备在线：每次连上重订信令主题、发一条上线记录（QoS 1）并发 `presence.changed`=1，断线发 `presence.changed`=0 后由客户端自己重连，`xiaotai_presence_heartbeat()` 让客户端任务在在线时发心跳记录（QoS 0）并发 `presence.heartbeat`，信令主题上的消息边收边分类，合格的发 `presence.signal`（`unbind` 带在 `args.text`）；可选的帧主题（`frame_topic`，与信令主题同一次订阅）上不超过 1024 字节的消息整条收齐后发 `presence.frame`（事件数据就是帧文本，解释归 L2 的 `core/protocol`），超长或中途接入的只计数；`xiaotai_presence_publish()` 把 L2 的一帧以 QoS 1 发到回执主题（`reply_topic`），未在线、无回执主题、超长都拒。事件都走框架事件队列，L2 在 owner 任务上按序收到。纯 C11，只用端口、`common/json` 的深度上限和框架。主机测试 `signal_scan`（逐条写明期望，任意切分与逐字节喂结果一致，深度上限两侧，逐字节替换）、`presence`（进程内 MQTT 代理：上线、心跳、分片信令、非法和别的主题、断线、重连被拒、再连上重订、订阅被拒、停止，以及框架订阅者按序收到的事件和计数；帧主题：分片帧收齐、正好 1024 字节通过、超长和空消息只计数、回执主题发出、两个主题之一被拒计一次订阅失败）。
- `rtc/`（组件 `xiaotai_rtc`）：TiRTC 只走官网包，见 [rtc/README.md](rtc/README.md)。会话核心 `xiaotai/rtc_session.h` 只依赖公开后端契约 `xiaotai/rtc_backend.h`（纯 C11，不含 TiRTC、ESP、FreeRTOS 头），主机测试用假后端跑完整状态机；回环后端 `xiaotai/rtc_loopback.h` 不联网，给没有 RTC 包的产品和测试用（可选延迟交付，按后端契约的 `poll` 在拥有者任务上送帧）。TiRTC 后端在 `rtc/tirtc/`（组件 `xiaotai_rtc_tirtc`，见 [rtc/tirtc/README.md](rtc/tirtc/README.md)），ESP-IDF 产品按开关选用，默认不带。
