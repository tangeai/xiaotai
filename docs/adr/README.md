# 架构决策记录（ADR）

本目录记录会影响公共接口、依赖规则或协作门禁的架构决定。架构唯一基准仍是
[PRD v2.1](../framework/architecture/prd-framework-architecture.md)。ADR 解释「为何这样定」，不替代 PRD 条文。

## 何时需要 ADR

出现下列任一情况时，先写 ADR：

- 接入新的芯片平台或新的原厂 SDK 系列。
- 修改界面契约、`board.json` Schema、外设驱动接口、统一芯片接口或其他跨层公开头。
- 修改模块依赖矩阵、六条铁律或目录归属。
- 引入新的架构层，或引入新的第三方库、闭源传输积木。
- 改变 `3.0` 的协作门禁，例如必过检查、代码所有者范围或规则文件保护方式。

只改某一层内部实现、且不触及上述边界时，不必单开 ADR。

## 流程

1. 复制 [template.md](template.md)，按序号新增 `NNNN-短标题.md`。
2. 先单独提交 ADR，按[分支规则](../../CONTRIBUTING.md#分支pr-与发布流程)选择目标分支。修复 3.0 缺陷及必要的测试、文档纠错提到 `3.0`，新功能、新板适配、新芯片和新驱动提到 `3.1`。[`main` 只接受带 `release` 标签的发版 PR](../../.github/workflows/reject-main-pr.yml)。
3. 评审通过并合并后，再按已接受的 ADR 提交实现 PR。
4. 若决定被后续 ADR 取代，在旧记录中标明取代它的编号，不直接改写已接受结论。

规则文件（根目录与各目录 `AGENTS.md`、`skills/`、`docs/framework/architecture/`、本目录）的修改同样单独开 PR，由代码所有者批准。

## 已接受记录

| 编号 | 标题 | 状态 |
|---|---|---|
| [0001](0001-pr-codeowners-ci.md) | 3.0 采用 PR、代码所有者与 CI 必过检查 | 已接受 |
| [0004](0004-rv1106-linux.md) | 幸狐 Pico Ultra W 接入嵌入式 Linux 平台 | 已接受 |
| [0005](0005-sifli-sf32lb52x-platform.md) | 思澈 SF32LB52x 黄山派的联网与语音接入边界 | 已接受 |

## 提议记录

| 编号 | 标题 | 状态 |
|---|---|---|
| [0002](0002-byle-jl701n-platform.md) | 百里 JL701N / BR28 平台接入与 Build 31 能力迁移 | 提议 |
| [0003](0003-beken-bk7258-platform.md) | Beken BK7258 双板迁入共享工程 | 提议 |
| [0006](0006-composition-root.md) | 3.0 组装根（Composition Root）与跨层装配边界 | 提议 |
| [0007](0007-framework-mechanism-vs-product-policy.md) | 3.0 机制归底座、策略归产品 | 提议 |
