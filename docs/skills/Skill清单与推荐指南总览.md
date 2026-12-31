# Skill 清单与推荐指南总览

[3.0 入口](../../ARCHITECTURE.md) · [AGENTS.md](../../AGENTS.md) · [PRD v2.1](../framework/architecture/prd-framework-architecture.md) · [分层协作框架](../framework/分层目录与Agent-Skill协作框架.md)

Skill 是写给 AI 开发工具和人照着执行的检查说明书，放在仓库根目录的 `skills/<名称>/SKILL.md`。
架构唯一基准是 PRD v2.1。旧六层 Skill 正文已按七层与模块依赖矩阵改写。

## 结论只有三种

| 结论 | 含义 | 后果 |
|---|---|---|
| **通过** | 每一项都有依据证明合规 | 可以合入 |
| **打回** | 至少一项违反规则 | 修改后重新提交；觉得规则不合理，另提改规则 PR |
| **待验证** | 没有违规，但缺证据（例如缺实板结果） | 审核人决定能否先合入并跟踪补证 |

每一项结论都要附依据：文件和行号、命令输出或测试名。没有依据的不能写「通过」。
编译通过只能记「已编译」，不能记「已实板验证」。

## 全部 Skill

| Skill | 负责层级 | 触发时机 | 输入 | 输出 | 产出物 | 拦截规则（打回条件摘要） |
|---|---|---|---|---|---|---|
| [pre-pr-check](../../skills/pre-pr-check/SKILL.md) | 全链路 | 提 PR 及追加返修提交前 | 基线差异与 `check_pr_ready.py` 自查结果 | 六条高频自查与差异审查结论 | PR 正文草案 | 门禁失败、文档红线、内存/板卡规范违约或验证失实 |
| [master-gate](../../skills/master-gate/SKILL.md) 总控把关 | 全链路 | 每个向 `3.0` 提的 PR；现场说不清是哪一层的问题 | 改动清单与内容；定位故障时加日志 | 改动归层、各 Skill 结论汇总、跨层断口 | PR 描述里的总控结论表 | 规则与实现混提；依赖矩阵违规；把编译写成实板通过；任一下级 Skill 打回 |
| [layer-l1-app](../../skills/layer-l1-app/SKILL.md) | ① 界面与交互 | 改 `app/`、交互与脚本插件 | 改动；`product.json`、能力表 | 检查项 A1～A12 的结论 | ① 检查结论表 | 越权依赖；直连网络或硬件；自持业务状态；出现芯片或器件型号 |
| [layer-l2-core](../../skills/layer-l2-core/SKILL.md) | ② 业务 | 改 `core/` 业务或 2.x 业务代码 | 改动；`product.json` | 检查项 C1～C12 的结论 | ② 检查结论表 | 出现 C++；自拼 HTTP/MQTT；回调里改状态；缺测试 |
| [layer-l3-net](../../skills/layer-l3-net/SKILL.md) | ④a 云服务与传输 | 改 `net/` 或 2.x 网络与 TiRTC 接入 | 改动；`board.json`；TiRTC 来源清单 | 检查项 N1～N12 的结论 | ④a 检查结论表 | TiRTC 离开 `net/rtc/tirtc/`；本层做媒体处理；替业务做决定 |
| [layer-l4-hal](../../skills/layer-l4-hal/SKILL.md) | ⑤ 外设抽象、⑥ 驱动、板级清单 | 改 `hal/`、`boards/`；新增开发板 | 改动；`board.json`；硬件证据 | 检查项 H1～H12 的结论 | ⑤⑥ 检查结论表 | 清单写产品字段；公开头含原厂类型；⑥ 层引入原厂 SDK 头；命名或裁剪矩阵不合格 |
| [layer-l5-port](../../skills/layer-l5-port/SKILL.md) | ⑦ 统一芯片接口与移植 | 改 `port/`；移植新系统 | 改动；原厂系统文档 | 检查项 P1～P10 的结论 | ⑦ 移植检查结论表 | 公开接口含原厂类型；反向依赖上层；违反内存域与栈契约；一致性测试失败 |
| [layer-l6-chip](../../skills/layer-l6-chip/SKILL.md) | ⑦ 原厂工程 | 改 `firmware/`、SDK 版本或补丁、分区 | 改动；`board.json`；板卡指南 | 检查项 F1～F12 的结论 | ⑦ 工程检查结论表 | 改原厂源码副本；混入 UI 或业务；把编译写成实板通过 |
| [port-new-chip](../../skills/port-new-chip/SKILL.md) | ⑦ 新芯片接入 | 接入新芯片或新 SDK 系列 | 芯片与 SDK 清单；可选接口清单 | 检查项 X1～X10 的结论 | 新芯片检查结论表 | 无 ADR；改 ①②③；重写可复用驱动 |
| [new-peripheral-driver](../../skills/new-peripheral-driver/SKILL.md) | ⑥ 跨芯片外设驱动 | 新增或修改 `hal/drivers/` | 器件资料；驱动与契约测试 | 检查项 D1～D9 的结论 | 驱动检查结论表 | 引入原厂头；按芯片复制驱动；缺模拟总线测试 |
| [product-ui](../../skills/product-ui/SKILL.md) | ① 与产品清单 | 改 `product.json`、产品界面或交互流程 | `product.json`；界面改动 | 检查项 U1～U8 的结论 | 产品界面检查结论表 | 产品清单含硬件名；界面越过契约；T1 误启用 Lua |
| [first-use](../../skills/first-use/SKILL.md) 首次使用与选配 | ① 与产品清单 | 第一次使用；想看仓库有什么；要选硬件、功能和页面 | 用户原话；`board.json`；`product.json` 或已有方案 | 方案、界面方案、`product.json` 和逐条核对结果 | 离线选配页与导出文件 | 必须有的功能缺硬件；仓库校验或生成不过；把待接的页面说成已生效 |
| [guide-serial-scheduling](../../skills/guide-serial-scheduling/SKILL.md) 串行调度推荐指南 | ②、③、公共基础 | 改回调、任务、队列、定时器、实时通信开关时序 | 改动 | 规则 S1～S10 的逐条结论 | 串行调度检查表 | 回调里改状态或联网；投递会阻塞；缺代次过滤 |
| [guide-call-arbitration](../../skills/guide-call-arbitration/SKILL.md) 资源仲裁推荐指南 | ③ 仲裁、② 业务、① 提示 | 改来电、AI、通话、对讲、实时查看或仲裁参数 | 改动；`product.json` | 场景对照与租约核对 | 场景对照表 | 来电无声消失；同步忙等抢占；仍按全局单槽互斥改仲裁 |
| [check-interaction-fallback](../../skills/check-interaction-fallback/SKILL.md) 交互降级检查 | ①、产品清单 | 改应用、页面流程、按键映射、语音控制、`product.json` | `board.json`；`product.json`；交互说明 | 设备形态与核心功能路径 | 核心功能覆盖表 | 无屏却有布局；核心功能缺路径或缺反馈 |
| [check-sdk-and-packaging](../../skills/check-sdk-and-packaging/SKILL.md) SDK 与打包检查 | ④a、⑦、清单、发布 | 改 TiRTC、原厂 SDK、两份清单、打包发布 | 改动；来源清单；两份清单；产物 | 哈希比对与清单规则结论 | SDK 与打包检查表 | TiRTC 无来源或哈希不符；私改私打包；未验证镜像作正式发布 |

## 调用关系

```text
                      master-gate（总控）
   ┌──────────┬──────────┬──────────┬──────────┬──────────┐
  ① layer-l1  ② layer-l2  ④a layer-l3  ⑤⑥ layer-l4  ⑦ port/chip
    │          │  │        │          │
    │          │  └── guide-serial-scheduling
    │          └───── guide-call-arbitration
    └── product-ui / check-interaction-fallback
               check-sdk-and-packaging ◀── 清单、TiRTC、SDK、发布
               port-new-chip / new-peripheral-driver ◀── 新芯片、新驱动
```

## AI 工具怎么用

- 打开仓库后先读根目录 [AGENTS.md](../../AGENTS.md)，再按目标目录的 `AGENTS.md` 和上表 Skill 执行。
- 向 `3.0` 提交前跑 [master-gate](../../skills/master-gate/SKILL.md)，并执行 `bash tools/check.sh`。
- 只改一层时，也可以直接点名该模块的 Skill。

## 推荐指南怎么演进

1. 所有 Skill 都是推荐指南：不按规则写的 PR 打回。
2. 认为规则不合理，单独提 PR 修改对应的 `SKILL.md` 和 `AGENTS.md`，写清现行条文、出问题的真实场景和新条文。
3. 改规则的 PR 由代码所有者批准；合入后检查立即按新规则执行。
4. 不得为让检查通过而修改 Skill、检查脚本或放宽阈值。
