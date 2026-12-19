---
name: master-gate
description: 小钛 3.0 总控把关。提 PR 前、合入前、或现场出现说不清是哪一层的问题时使用：把改动逐个归层，调用对应的层检查 Skill 和推荐指南 Skill，检查跨层依赖方向，汇总成“通过、打回、待验证”结论，并按数据流定位跨层故障的首个断口。
---

# 总控把关

> **已被取代（2026-12-19）**：自 2026-12-19 起，xiaotai 架构以 [架构产品需求文档 v2.1](../../docs/framework/architecture/prd-framework-architecture.md) 为唯一基准。本文按旧「六层架构」编写，仅供历史参考；与新文档冲突时以新文档为准。完整改写将在 P0 代码拆分时同步完成。

> **推荐指南**：不按本指南的 PR 打回；认为规则不合理，提 PR 修改本文件和对应边界文档，评审通过即合入。
> 依据：[六层总览](../../docs/architecture/00-六层架构总览与公共能力.md)、[分层协作框架](../../docs/framework/分层目录与Agent-Skill协作框架.md)。

## 什么时候用

- 任何向 `3.0` 分支提交的 PR，提交前跑一次，结论贴进 PR 描述。
- 审核人合入前复核一次。
- 现场或测试发现问题，但说不清该哪一层修时。

## 输入

- 本次改动清单：`git diff --name-only origin/3.0...HEAD`
- 改动内容：`git diff origin/3.0...HEAD`
- 定位故障时：现象描述、设备日志、AT 指令状态输出、失败的测试

## 第一步：逐个文件归层

按路径前缀归层，从上往下第一条命中为准：

| 路径 | 归属 |
|---|---|
| `docs/architecture/`、`docs/framework/`、`skills/`、`.github/`、`AGENTS.md`、`README.3.0.md` | 规则本身 |
| `app/`、`products/` | L1 应用层（含呈现与交互） |
| `core/` | L2 核心业务层 |
| `net/` | L3 通信网络层 |
| `hal/`、`boards/` | L4 硬件外设抽象层 |
| `port/` | L5 系统移植层（RTOS 适配） |
| `firmware/` | L6 芯片与原厂 SDK 层 |
| `common/`、`tools/` | 公共能力 |
| `product/`、`platforms/` | 2.x 待迁移代码，按[对照表](../../docs/framework/分层目录与Agent-Skill协作框架.md#2x-目录到-30-层的对照)归到所属层 |
| `tests/`、其余 `docs/` | 跟随被测或被描述的层 |

对不上任何一条的路径，列为“未归层”，结论记“待验证”，请作者说明。

## 第二步：判断是否该拆 PR

- 一个 PR 只动一层。动了两层及以上 → **打回**，请按“接口先行”拆分。
- 例外，不打回：纯迁移 PR（只搬位置、行为不变，且说明了覆盖它的测试）；与改动配套的测试和文档；改规则 PR 同时改了对应的检查 Skill。

## 第三步：调用检查 Skill

| 触发条件 | 调用 |
|---|---|
| 涉及某层 | 该层的 `layer-l1-app` ～ `layer-l6-chip` |
| 改了业务回调、任务、队列、调度或实时通信的开关时序 | [guide-serial-scheduling](../guide-serial-scheduling/SKILL.md) |
| 改了来电、AI 会话、通话、房间、实时查看的进入与退出 | [guide-call-arbitration](../guide-call-arbitration/SKILL.md) |
| 改了交互、按键、语音控制、页面流程，或任何 `product.json` | [check-interaction-fallback](../check-interaction-fallback/SKILL.md) |
| 改了 TiRTC 包或来源清单、原厂 SDK 版本或补丁、`board.json`、`product.json`、打包发布 | [check-sdk-and-packaging](../check-sdk-and-packaging/SKILL.md) |

## 第四步：全链路检查

1. **依赖方向**：在改动文件里找引用其他目录头文件的语句，对照下表，不在“允许”里的即**打回**。

   | 改动所在 | 允许引用 |
   |---|---|
   | `app/` | `core/` 公开接口、`common/`、LVGL |
   | `core/` | `net/` 公开接口、`hal/include/`、`common/` |
   | `net/` | `hal/include/`（采播）、`port/`、`common/`；`net/<平台>/` 可用原厂网络栈；只有 `net/rtc/` 可用 TiRTC |
   | `hal/`、`boards/` | `port/`、`common/`；`hal/drivers/` 和板级适配可用原厂外设驱动 |
   | `port/` | 只有 `port/<平台>/` 可用原厂系统 |
   | `common/` | `port/` |
   | `firmware/` | 组装各层，不被任何层引用 |

2. **公共能力不反向依赖**：`common/` 引用了 `app/` 或 `core/` → **打回**。
3. **规则与检查同步**：改了 `docs/architecture/` 的规则却没改对应 Skill（或反过来）→ **打回**。
4. **2.x 路径**：`product/`、`platforms/` 里的越层问题记为“待迁移”提示，不打回；新代码必须写进 3.0 目录。

## 第五步：汇总结论

- 任一项“打回” → 总结论**打回**。
- 没有打回、但有“待验证”（例如缺实板证据）→ 总结论**待验证**，由审核人决定能否先合入并跟踪。
- 全部通过 → **通过**。
- 按 `.github/CODEOWNERS`（生效前看 `CODEOWNERS.draft`）写出需要谁审核；涉及受保护目录时注明“约定至少两人通过”。

## 定位跨层故障

按数据流从上往下逐道边界对账，**第一处输入输出对不上的边界就是断口**，交给那一层的 Agent：

```text
用户操作 → L1 是否投出意图 → L2 状态是否按意图变化 → L2 是否向 L3/L4 发出操作
        → L3 会话与收发计数是否守恒 / L4 零件是否就绪 → L5 任务与内存是否正常 → L6 原厂日志
```

- 证据先行：先取日志和 AT 指令状态，再看代码；没有证据的边界标“未知”，不算通过。
- 每定位一处断口，把复现场景补进本该拦住它的 Skill 或测试（反例回灌）。

## 输出

```text
## 总控把关结论：通过 / 打回 / 待验证

改动归层：L? （受保护 / 适配层 / 开放层）
需要审核：{维护人角色}

| 编号 | 检查项 | 结论 | 依据（文件:行 或 命令输出） | 怎么改 |
|---|---|---|---|---|
| G1 | 是否单层 | | | |
| G2 | 依赖方向 | | | |
| G3 | 层检查 Skill：layer-l? | | | |
| G4 | 推荐指南 Skill | | | |
| G5 | 规则与检查同步 | | | |

跨层故障定位（如有）：首个断口在 L?，证据：……
```
