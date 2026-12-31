# core/ · ② 业务

本目录用原生 C 维护 AI、通话、对讲、联系人、云端业务与协议状态机，并向界面契约提供动作与状态快照。过渡期内 `media/` 承载 ④b 媒体处理。

先读：[core/AGENTS.md](AGENTS.md) · [PRD v2.1 第 5.2、5.5 节](../docs/framework/architecture/prd-framework-architecture.md) · 检查：[layer-l2-core](../skills/layer-l2-core/SKILL.md)。

## 目录

| 路径 | 内容 |
|---|---|
| `identity/` | 设备身份、绑定代次与指纹 |
| `live/` | 实时通话、AI、房间和会话租约管理 |
| `media_plugins/` | 可选媒体分析插件，包括 `companion/` 下的视觉检测 |
| `media/` | 通话媒体编解码与帧检查（过渡期 ④b） |
| `call/` | 一路通话的状态机与媒体收发 |
| `ai_chat/` | AI 对话状态机与字幕 |
| `intercom/` | 多人对讲房间 |
| `protocol/` | 协议帧解析与生成 |
| `contacts/` | 联系人簿 |
| `cloud/` | 云服务接入、首次绑定和[实时业务启动](cloud/assembly/live_start.c) |
| `desk/` | 保留桌面样例和监测逻辑。[构建配置](desk/CMakeLists.txt)引入 `live/CMakeLists.txt`，将实时业务源码加入同一组件，并公开两个目录的头文件 |
| `bridge/` | 在线连接与桌面样例之间的信令桥；`assembly/` 把桌面业务装配成一个整体给桌面前端启动 |
