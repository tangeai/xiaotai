---
name: layer-l6-chip
description: 小钛 3.0 ⑦ 原厂工程检查。改动 firmware/ 原厂工程、原厂 SDK 版本或补丁、分区表、烧录布局、工具链时使用：检查是否改了原厂 SDK 源码副本、版本是否锁定、原厂工程里是否混入业务与产品选择、是否提交了本机文件或凭证，给出通过、打回或待验证。
---

# ⑦ 原厂工程检查

> **推荐指南**：不按本指南的 PR 打回；认为规则不合理，提 PR 修改本文件和 [firmware/AGENTS.md](../../firmware/AGENTS.md)，评审通过即合入。
> 依据：[PRD v2.1](../../docs/framework/architecture/prd-framework-architecture.md) 第 5.8、6 节。
> 本层属适配层；分区与升级形态的改动按受保护处理。

## 什么时候用

改动落在 `firmware/`，或 2.x `platforms/<平台>/tools/` 中的原厂构建脚本与 SDK 补丁时。

## 输入

- 改动清单与改动内容
- 目标板的 `board.json` 与板卡指南

## 检查步骤

| 编号 | 检查什么 | 怎么查 | 不合格 |
|---|---|---|---|
| F1 | 不改原厂源码副本 | 有没有提交改过的原厂 SDK 源码 | 打回，改为补丁文件 |
| F2 | 补丁登记 | 每个原厂补丁是否写明来源、原因、上游状态 | 缺失即打回 |
| F3 | 版本锁定 | `board.json` 的 SDK 版本、板卡指南里的 SDK 与工具链版本是否明确且一致 | 不明确或不一致即打回 |
| F4 | TiRTC 合规 | 原厂工程里有没有私改或私打包的 TiRTC | 调用 [check-sdk-and-packaging](../check-sdk-and-packaging/SKILL.md) |
| F5 | 不混业务与启动装配边界 | `firmware/` 已取消整体豁免：除带精确生成器横幅的 `generated/xiaotai_board_gen.c`（仅引 `board_ops.h` 与 `hal/drivers` 公开头）与 `firmware/**/main/main.c` 入口（仅引 SDK、⑦ 公开非网络头、芯片中立入口 `xiaotai/app_start.h` 和过渡兼容入口 `xiaotai/esp_app.h`）外，是否混入 UI、业务编排、云路径或媒体流控 | 打回（存量过渡项仅允许在 `tools/3_0_boundary_exceptions.json` 只减不增） |
| F6 | 板级配置一致 | 原厂工程里的引脚和外设参数是否与 `board.json` 一致 | 不一致即打回 |
| F7 | 不硬合并平台 | 有没有把不同芯片平台的原厂工程合并成一个 | 打回 |
| F8 | 不提交本机文件 | 有没有本机工具链、构建目录、设备密钥、无线网络凭证、本机路径 | 打回 |
| F9 | 分区改动 | 分区表或升级形态改动是否附核对结果和实板证据 | 缺失即打回 |
| F10 | 干净环境构建与烧录清单 | 目标板是否完整构建通过；ESP-IDF 改动是否通过 `env -u IDF_PATH python3 tools/build.py --board <board-id>` 验证并核对 `flasher_args.json` | 失败即打回；未跑记「待验证」 |
| F11 | 产物与发布 | 产物命名、哈希、发布说明是否遵守仓库的统一发行规则 | 不符即打回 |
| F12 | 验证状态 | 是否把「已编译」写成「已实板验证」 | 打回 |

## 打回条件汇总

F1～F3、F5～F9、F11、F12 任一不合格，F4 的 SDK 检查打回，或 F10 构建失败。

## 输出

```text
## ⑦ 原厂工程检查结论：通过 / 打回 / 待验证

目标工程：firmware/<平台>/<芯片>/<工程>

| 编号 | 结论 | 依据（文件:行 或 命令输出） | 怎么改 |
|---|---|---|---|
| F1 | | | |
| …… | | | |
```
