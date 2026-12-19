# Skill 清单与推荐指南总览

> **已被取代（2026-12-19）**：自 2026-12-19 起，xiaotai 架构以 [架构产品需求文档 v2.1](../framework/architecture/prd-framework-architecture.md) 为唯一基准。本文按旧「六层架构」编写，仅供历史参考；与新文档冲突时以新文档为准。完整改写将在 P0 代码拆分时同步完成。

[3.0 入口](../../README.3.0.md) · [六层总览](../architecture/00-六层架构总览与公共能力.md) · [分层协作框架](../framework/分层目录与Agent-Skill协作框架.md)

Skill 是写给 AI 开发工具（以及人）照着执行的检查说明书，放在仓库根目录的 `skills/<名称>/SKILL.md`。每层一个检查 Skill，加一个总控 Skill 串联全链路，再加四个专项 Skill 承载会上定下的推荐指南。

## 结论只有三种

| 结论 | 含义 | 后果 |
|---|---|---|
| **通过** | 每一项都有依据证明合规 | 可以合入 |
| **打回** | 至少一项违反规则 | 修改后重新提交；觉得规则不合理，另提改规则 PR |
| **待验证** | 没有违规，但缺证据（例如缺实板结果） | 审核人决定能否先合入并跟踪补证 |

每一项结论都要附依据：文件和行号、命令输出或测试名。没有依据的不能写“通过”。

## 全部 Skill

| Skill | 负责层级 | 触发时机 | 输入 | 输出 | 产出物 | 拦截规则（打回条件摘要） |
|---|---|---|---|---|---|---|
| [master-gate](../../skills/master-gate/SKILL.md) 总控把关 | 全链路 | 每个向 `3.0` 提的 PR，提交前与合入前；现场说不清是哪层的问题 | 改动清单与内容；定位故障时加日志与 AT 指令状态 | 改动归层、需要谁审核、各 Skill 结论汇总、跨层断口 | PR 描述里的总控结论表 | 一个 PR 动了多层；依赖方向违规；公共能力反向依赖；规则改了检查没同步；任一下级 Skill 打回 |
| [layer-l1-app](../../skills/layer-l1-app/SKILL.md) | L1 应用层（含呈现与交互） | 改 `app/`、`products/`、交互与脚本插件 | 改动；`product.json`、`board.json` | 检查项 A1～A12 的结论 | L1 检查结论表 | 越层引用；直接调协议或碰硬件；按板分支；自持业务状态；界面线程阻塞；不走意图；自行抢占通道；缺测试 |
| [layer-l2-core](../../skills/layer-l2-core/SKILL.md) | L2 核心业务层 | 改 `core/` 或 2.x 业务代码 | 改动；`product.json` | 检查项 C1～C12 的结论 | L2 检查结论表 | 出现 C++；越层；自拼协议；回调里改状态；模块互调；缺代次过滤；来电丢弃或直接打断；会话期写闪存；主机测试失败或缺 |
| [layer-l3-net](../../skills/layer-l3-net/SKILL.md) | L3 通信网络层 | 改 `net/` 或 2.x 网络与 TiRTC 接入 | 改动；`board.json`；TiRTC 来源清单 | 检查项 N1～N12 的结论 | L3 检查结论表 | TiRTC 头外泄；为业务单开专用接口；错误码透传；回调做业务；替 L2 做决定；切换会话销毁协议栈；重连不去重 |
| [layer-l4-hal](../../skills/layer-l4-hal/SKILL.md) | L4 硬件外设抽象层 | 改 `hal/`、`boards/`；新增开发板 | 改动；`board.json`；硬件证据 | 检查项 H1～H11 的结论、建议级别 | L4 检查结论表 | 清单校验失败；清单写产品字段；级别不符；零件接口含原厂类型；声明与实物不一致；驱动做业务；回调违反实时规则；宏拼配置 |
| [layer-l5-port](../../skills/layer-l5-port/SKILL.md) | L5 系统移植层（RTOS 适配） | 改 `port/`；移植新系统 | 改动；原厂系统文档 | 检查项 P1～P9 的结论 | L5 检查结论表 | 公开接口含原厂类型；对象尺寸无断言或会变；壳里写业务；自造系统能力；静默失败；落点检查被绕过；优先级倒挂；一致性测试失败 |
| [layer-l6-chip](../../skills/layer-l6-chip/SKILL.md) | L6 芯片与原厂 SDK 层 | 改 `firmware/`、原厂 SDK 版本或补丁、分区 | 改动；`board.json`；板卡指南 | 检查项 F1～F11 的结论 | L6 检查结论表 | 改原厂源码副本；补丁未登记；版本未锁定；混入业务；板级配置与清单不一致；提交本机文件；分区改动无证据；构建失败 |
| [guide-serial-scheduling](../../skills/guide-serial-scheduling/SKILL.md) 串行调度推荐指南 | L2、L3（调度相关） | 改回调、任务、队列、定时器、实时通信开关时序 | 改动 | 规则 S1～S10 的逐条结论；规则异议 | 串行调度检查表 | 回调里改状态或联网；投递会阻塞；单步无时限；缺代次过滤；并行开两条会话；缺迟到回调等测试 |
| [guide-call-arbitration](../../skills/guide-call-arbitration/SKILL.md) 通道占用推荐指南 | L2（仲裁）、L1（提示） | 改来电、AI、通话、对讲、实时查看的进入退出；改仲裁参数 | 改动；`product.json` | 七个场景的期望与实际对照；与现状差异 | 场景对照表 | 来电无声消失；一来电就打断当前会话；接听不抢占；拒接打断当前会话；多路来电不按先接者占用；改策略无理由 |
| [check-interaction-fallback](../../skills/check-interaction-fallback/SKILL.md) 交互降级检查 | L1、产品清单 | 改应用、页面流程、按键映射、语音控制、`product.json` | `board.json`；`product.json`；交互说明 | 设备形态；七项核心功能的操作路径与反馈 | 核心功能覆盖表 | 无屏却有布局；该开语音控制没开；任一核心功能缺路径或缺反馈；按键含义冲突 |
| [check-sdk-and-packaging](../../skills/check-sdk-and-packaging/SKILL.md) SDK 与打包检查 | L3、L6、清单、发布 | 改 TiRTC 包或来源清单、原厂 SDK、两份清单、打包发布 | 改动；来源清单；两份清单；产物 | 哈希比对结果；清单规则 B、P 的结论；发布合规 | SDK 与打包检查表 | TiRTC 无来源清单或哈希不符；私改私打包；非官方渠道；清单越界或级别不符；产物含敏感信息；未验证镜像作正式发布 |

## 调用关系

```text
                      master-gate（总控）
   ┌──────────┬──────────┬──────────┬──────────┬──────────┐
 layer-l1   layer-l2   layer-l3   layer-l4   layer-l5   layer-l6
    │          │  │        │          │                    │
    │          │  └── guide-serial-scheduling              │
    │          └───── guide-call-arbitration               │
    └── check-interaction-fallback                         │
               check-sdk-and-packaging ◀── l3、l4、l6 与清单改动
```

## AI 工具怎么用

- 在仓库根目录打开 AI 开发工具，告诉它“按 `skills/master-gate/SKILL.md` 检查当前分支相对 `3.0` 的改动”，它会逐步归层、调用下级 Skill 并输出结论表。
- 只改一层时，也可以直接点名该层的 Skill。
- `AGENTS.md` 已写明 3.0 分支先读哪些文件；需要让某个工具自动发现这些 Skill 时，在它的 Skill 目录里放一个指向 `skills/` 的链接即可，不复制内容。

## 推荐指南怎么演进

1. 所有 Skill 都是推荐指南：不按规则写的 PR 打回。
2. 认为规则不合理，提 PR 修改对应的 `SKILL.md` 和边界文档，写清现行条文、出问题的真实场景（最好附反例）和新条文。
3. 改规则的 PR 属受保护档，评审通过即合入；合入后检查立即按新规则执行。
4. 现场每发现一处没拦住的问题，就把复现场景补进本该拦住它的 Skill。
