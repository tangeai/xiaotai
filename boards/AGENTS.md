# boards/ · 板级硬件事实

先读根目录 [AGENTS.md](../AGENTS.md) 与 [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) 第 8.1 节。检查用 [layer-l4-hal](../skills/layer-l4-hal/SKILL.md) 与 [check-sdk-and-packaging](../skills/check-sdk-and-packaging/SKILL.md)。

## 可做

- 维护 `boards/<vendor>/<board>/board.json`：芯片、SDK 版本、Flash/PSRAM、外设型号与引脚、电源时序、硬件证据路径。
- 已有驱动可覆盖的新板，只填清单与必要板级钩子。
- 硬件结论写在 Hardware IR 或探测报告中，并保留证据等级。

## 不可做

- `board.json` 不写产品功能、应用列表、交互布局或仲裁策略。
- 不从外观相近的板猜测引脚、电源或存储容量；未知项标 `unknown` 再实测。
- 不把板卡清单当作硬件证明。
- 不在本目录编写产品 UI 或业务状态机。

## 本层接口

- `board.json` Schema 与器件目录、芯片引脚描述。
- 一次构建只选择一块板和一个变体。

## 验证

- `python3 tools/build.py --validate`。
- 目标板完整构建记「已编译」。
- 未完成对应实板步骤时记「待实板验证」。
