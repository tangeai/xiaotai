# net/ · L3 通信网络层

先读：[边界文档](../docs/architecture/03-L3通信网络层边界.md) · 检查：[layer-l3-net](../skills/layer-l3-net/SKILL.md) · [分层协作框架](../docs/framework/分层目录与Agent-Skill协作框架.md)

| 项 | 内容 |
|---|---|
| 放什么 | HTTP、WebSocket、MQTT 的统一读写操作与协议逻辑；`<平台>/` 放按芯片的实现；`rtc/` 放 TiRTC 隔离代码与官网包来源清单；媒体处理。 |
| 不放什么 | 改动或私下打包 TiRTC、让 TiRTC 头文件流出 `rtc/`、替上层做业务决定。 |
| 可以依赖 | L4 采播接口、L5 移植壳、公共能力；按平台实现可用原厂网络栈。 |
| 2.x 迁移来源 | `platforms/common/tirtc/`；`platforms/<平台>/` 中的平台客户端、网络管理、TiRTC 接入；`platforms/<平台>/third_party/tirtc/`。 |
| 修改权限 | 统一接口与 `rtc/` 受保护；`<平台>/` 实现为适配层。 |

本目录是 3.0 的目标位置。2.x 代码按层用轻 PR 逐步迁入，每次只搬一块、行为不变。

**给本层 Agent**：开工前读上面的边界文档和检查 Skill；只改本目录及其测试；需要别层提供新接口时，按协作框架写跨层接口变更单，不直接改别层。
