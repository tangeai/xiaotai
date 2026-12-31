# net/ · ④a 云服务与传输

本目录是设备与云端交互的出口：云服务语义接口、HTTP/MQTT 通道、可插拔音视频传输积木与统一普通数据通道。TiRTC 只在 `rtc/tirtc/` 内集成官网包。媒体处理不在本层。

先读：[net/AGENTS.md](AGENTS.md) · [PRD v2.1 第 5.4 节](../docs/framework/architecture/prd-framework-architecture.md) · 检查：[layer-l3-net](../skills/layer-l3-net/SKILL.md)、[check-sdk-and-packaging](../skills/check-sdk-and-packaging/SKILL.md)。

## 目录

| 路径 | 内容 |
|---|---|
| `src/`、`include/` | 跨平台网络引擎与公开头 |
| `esp-idf/`、`beken/`、`host/` | 平台网络驱动与主机适配 |
| `linux/` | 嵌入式 Linux 网络适配。[托管模式](linux/managed.c)订阅已有站点服务，由该服务负责关联、配置和 DHCP |
| `discovery/` | 服务发现 |
| `api/` | 业务 HTTP API |
| `signaling/` | 信令与在线 |
| `rtc/` | RTC 契约、会话核心与后端 |
| `web/` | 配网页面 |
| `tests/` | 主机测试 |
