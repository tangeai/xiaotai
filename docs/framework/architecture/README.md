# 小钛 AI 设备框架 · 架构需求与评审

[文档中心](../../README.md) · [3.0 架构入口](../../../ARCHITECTURE.md) · [AGENTS.md](../../../AGENTS.md) · [分层协作框架](../分层目录与Agent-Skill协作框架.md) · [ADR](../../adr/README.md)

本目录收录架构需求、评审记录和架构图。自 2026-12-19 12:30（UTC+8）起，[PRD v2.1](prd-framework-architecture.md) 是唯一架构基准。查当前实现请看[目录导览](../../../ARCHITECTURE.md#目录导览)，评审报告仅描述当时的代码。

## 文档索引

| 文档 / 资产 | 说明 | 对应基线 / 日期 |
|---|---|---|
| [架构产品需求文档（PRD v2.1）](prd-framework-architecture.md) | 规定七层依赖矩阵、界面契约、资源仲裁、独立媒体管线、传输与统一数据通道、芯片接口、扩展边界和验收要求 | 2026-12-19，基于 `3.0@3300fe1` 评审、12:01 深度评估及 12:28、12:30 的架构决策（UTC+8） |
| [3.0 架构评审与框架设计评估报告](review-3.0-2026-12-19.md) | 记录逐层发现、构建结果、六条铁律的检查证据、可行性评估、决策依据和改进建议 | 2026-12-19，提交 `3300fe1` |
| [七层架构全景图（v1 基线）](assets/seven-layer-architecture-v2.jpg) | v1 阶段绘制的七层概念总图，保留作历史基线对照；最新依赖矩阵、旁侧仲裁服务、端侧独立媒体管线、统一数据通道及取消 WebSocket 后的结构见 PRD v2.1 Mermaid 架构图 | 2026-12-19 |

## 执行规则

- 架构以本目录的 [PRD v2.1](prd-framework-architecture.md) 为唯一基准。
- 面向贡献者的执行规则以根目录 [AGENTS.md](../../../AGENTS.md)、各目录 `AGENTS.md`、[skills/](../../../skills/master-gate/SKILL.md) 与 [ADR](../../adr/README.md) 为准。
- 代码检查以仓库现有脚本为准；文字规则以 PRD 与 AGENTS.md 为准。
