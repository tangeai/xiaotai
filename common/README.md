# common/ · 公共基础

本目录提供不含具体业务语义的公共接口与实现。③ 资源仲裁在独立目录定型前，继续放在 `framework/`。

先读：[common/AGENTS.md](AGENTS.md) · [PRD v2.1 第 5.3、5.9 节](../docs/framework/architecture/prd-framework-architecture.md) · 检查：[master-gate](../skills/master-gate/SKILL.md)。仲裁规则另读 [guide-call-arbitration](../skills/guide-call-arbitration/SKILL.md)。

## 目录

| 路径 | 内容 |
|---|---|
| `framework/` | 事件调度框架与过渡期资源仲裁 |
| `json/` | JSON 解析、查询与写出 |
| `eventlog/` | 事件日志 |
| `at/` | AT 指令与只读诊断控制台 |
