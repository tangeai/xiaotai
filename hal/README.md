# hal/ · ⑤ 外设抽象与 ⑥ 跨芯片外设驱动

`include/` 与 `src/` 提供统一逻辑外设接口和能力表。`drivers/` 放按器件型号注册、可跨芯片复用的控制面驱动。板级硬件事实在 `boards/`。

先读：[hal/AGENTS.md](AGENTS.md) · [boards/AGENTS.md](../boards/AGENTS.md) · [PRD v2.1 第 5.6、5.7 节](../docs/framework/architecture/prd-framework-architecture.md) · 检查：[layer-l4-hal](../skills/layer-l4-hal/SKILL.md)。新增驱动另读 [new-peripheral-driver](../skills/new-peripheral-driver/SKILL.md)。

## 目录

| 路径 | 内容 |
|---|---|
| `include/` | 零件接口与 `board_ops` |
| `src/` | 查询、启动与能力推导 |
| `needs.json` | 能力位的唯一来源 |
| `drivers/` | 可复用器件驱动 |
| `tests/` | 桩板启动测试 |
