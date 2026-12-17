# products/ · 产品功能清单

先读：[board.json 与 product.json 职责说明](../docs/architecture/07-board与product配置职责说明.md) · 检查：[check-interaction-fallback](../skills/check-interaction-fallback/SKILL.md)、[check-sdk-and-packaging](../skills/check-sdk-and-packaging/SKILL.md)

每个产品一个子目录：`products/<产品 ID>/product.json`。它只写“这个产品要开什么”：用哪块板、按哪一级出包、启用哪些应用和功能、用什么交互和布局、通道仲裁参数、可选插件。

| 项 | 内容 |
|---|---|
| 放什么 | 每个产品一份 `product.json` |
| 不放什么 | 引脚、器件型号、芯片名、内存字节数、SDK 版本（这些属于 `boards/` 里的 `board.json`） |
| 约束 | 产品级别不高于板子；功能需要的能力板子都有；无屏时交互降级可达 |
| 2.x 迁移来源 | `boards/*/*/board.json` 中 `variants` 的交互配置档与布局档 |
| 修改权限 | 开放层：一名维护人审核 + 检查 Skill 通过 |

`doorbell-lckfb-esp32s3/` 是格式参考样例，用来演示和测试校验规则；2.x 构建不读取 `product.json`。3.0 的工程由 `tools/generate_3_0_config.py` 读板清单和产品清单生成构建配置（`waveshare-p4-basic/` 已经这样用），见职责说明里的“Builder”一节。提交前运行 `python3 tools/check_3_0_boundaries.py`，P1～P7 任一项不过即失败。

与 2.x 的 `product/`（业务代码目录）不是一回事：`product/` 里的代码会按层迁入 `app/` 和 `core/`，本目录只放清单。
