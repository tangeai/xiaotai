---
name: layer-l4-hal
description: 小钛 3.0 ⑤ 外设抽象与 ⑥ 驱动、板级清单检查。改动 hal/ 或 boards/、新增开发板或外设、修改 board.json 时使用：检查公开头是否不含原厂类型，board.json 是否只写硬件，驱动是否只走统一总线，给出通过、打回或待验证。
---

# ⑤⑥ 外设抽象、驱动与板级清单检查

> **推荐指南**：不按本指南的 PR 打回；认为规则不合理，提 PR 修改本文件和 [hal/AGENTS.md](../../hal/AGENTS.md)，评审通过即合入。
> 依据：[PRD v2.1](../../docs/framework/architecture/prd-framework-architecture.md) 第 5.6、5.7、8.1 节。
> `hal/include/` 与 `board.json` Schema 属受保护路径；驱动和板级清单实现属适配层。

## 什么时候用

改动落在 `hal/`、`boards/`，或 2.x `platforms/` 中的外设适配代码时；新增开发板时必用。

## 输入

- 改动清单与改动内容
- 目标板的 `board.json`、硬件证据（原理图来源、硬件中间表示或探测报告）

## 检查步骤

| 编号 | 检查什么 | 怎么查 | 不合格 |
|---|---|---|---|
| H1 | 清单格式 | 运行 `python3 tools/build.py --validate` | 失败即打回 |
| H2 | 只写硬件 | `board.json` 里有没有应用、功能、交互方式、仲裁参数等产品字段 | 打回 |
| H3 | 级别判定 | 按 PRD 硬件分级核对清单 `tier` | 不符即打回；未列名芯片记「待验证」 |
| H4 | 公开头干净 | `hal/include/` 里有没有原厂类型、原厂头文件、引脚号 | 打回 |
| H5 | 声明与实物一致 | 清单声明的外设在板级适配里有没有对应零件 | 打回 |
| H6 | 驱动不做业务 | 驱动里有没有替业务做决定 | 打回 |
| H7 | 实时规则 | 中断和采播回调里有没有加锁、分配内存、打日志 | 打回 |
| H8 | ⑥ 层依赖与板级文件 | `hal/drivers/` 任意子目录是否 `#include` 原厂 SDK 或 RTOS 头、按芯片复制驱动，或 `boards/` 下新增手写 `board.c`（特殊电路须用 `wiring.hooks` + `board_hooks.c`） | 打回 |
| H9 | 屏与触摸解耦 | 触摸是否仍绑在屏幕结构体中且无法独立缺省 | 打回 |
| H10 | 命名与裁剪矩阵 | 新增或改名 `board.json` 的 `id` 是否按厂商官方型号全小写连字符转写（仅引脚不兼容改版经维护者确认保留版次后缀）；改动 `board_wiring` / `board_codegen` / `product_build` 时，裁剪矩阵是否覆盖 `companion`、`doorbell`、`elderly-care`、`voice-companion` 四份产品清单与可选引脚缺省用例 | 不合规或矩阵失败即打回 |
| H11 | 硬件证据 | 新外设的型号和参数能否追溯到原理图或探测报告 | 不能追溯记「待验证」 |
| H12 | 实板证据 | 采播、显示、按键是否逐项实测 | 未测项写「待实板验证」 |

H10 按 `products/*/product.json` 的 `id` 区分产品。按板卡能力核对裁剪后的[交互档位](../../docs/product/PRODUCT_INTERACTION_PROFILES.md)，包括 `touch-full`、`display-key` 和 `headless-key`。例如，`voice-companion` 使用 `headless-key` 档位。

## 打回条件汇总

H1～H10 任一不合格。

## 输出

```text
## ⑤⑥ 外设与板级检查结论：通过 / 打回 / 待验证

目标板：<板卡 ID>；清单级别：T?

| 编号 | 结论 | 依据（文件:行 或 命令输出） | 怎么改 |
|---|---|---|---|
| H1 | | | |
| …… | | | |
```
