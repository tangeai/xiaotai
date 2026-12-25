# core/ · ② 业务

本目录用原生 C 维护 AI、通话、对讲、联系人、云端业务与协议状态机，并向界面契约提供动作与状态快照。过渡期内 `media/` 承载 ④b 媒体处理。

先读：[core/AGENTS.md](AGENTS.md) · [PRD v2.1 第 5.2、5.5 节](../docs/framework/architecture/prd-framework-architecture.md) · 检查：[layer-l2-core](../skills/layer-l2-core/SKILL.md)。

## 目录

| 路径 | 内容 |
|---|---|
| `identity/` | 设备身份、绑定代次与指纹 |
| `media/` | 通话媒体编解码与帧检查（过渡期 ④b） |
| `call/` | 一路通话的状态机与媒体收发 |
| `ai_chat/` | AI 对话状态机与字幕 |
| `intercom/` | 多人对讲房间 |
| `protocol/` | 协议帧解析与生成 |
| `contacts/` | 联系人簿 |
| `cloud/` | 云端业务接到核心层 |
| `desk/` | 3.0 样例业务 |
| `bridge/` | 在线连接与桌面样例之间的信令桥；`assembly/` 把桌面业务装配成一个整体给桌面前端启动 |
