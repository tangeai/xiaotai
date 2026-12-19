# 分层目录与 Agent、Skill 协作框架

> **已被取代（2026-12-19）**：自 2026-12-19 起，xiaotai 架构以 [架构产品需求文档 v2.1](architecture/prd-framework-architecture.md) 为唯一基准。本文按旧「六层架构」编写，仅供历史参考；与新文档冲突时以新文档为准。完整改写将在 P0 代码拆分时同步完成。

[3.0 入口](../../README.3.0.md) · [六层总览](../architecture/00-六层架构总览与公共能力.md) · [Skill 清单](../skills/Skill清单与推荐指南总览.md) · [权限草案](../../.github/CODEOWNERS.draft) · [PR 模板](../../.github/pull_request_template.md)

这份文档回答四件事：代码放哪个文件夹；每层由哪个 Agent 负责、能看什么、能改什么；改动由哪个 Skill 检查；谁有权审核合入。

协作方式是**每层一个专属 Agent + 一个检查 Skill，再加一个总控 Skill 把关全链路**。原因很直接：AI 擅长局部优化、不擅长全局，把边界先写死，让每个 Agent 只管一层，出错时也能按层定位。

## 3.0 目录树

```text
xiaotai/（3.0 分支）
├── README.md                       2.x 使用说明（保留，顶部加 3.0 指引）
├── README.3.0.md                   3.0 架构总入口
├── AGENTS.md                       AI 代理须知（追加 3.0 分层指引）
├── app/                            L1 应用层（含呈现与交互）
│   └── plugins/                    可选脚本插件（Lua 等，渲染依赖 LVGL）
├── core/                           L2 核心业务层（纯 C）
├── net/                            L3 通信网络层：统一读写操作与协议逻辑
│   ├── <平台>/                     按芯片实现，可用原厂网络栈
│   └── rtc/                        TiRTC 隔离 + 官网包来源清单
├── hal/                            L4 硬件外设抽象层
│   ├── include/                    零件接口
│   └── drivers/                    可复用器件驱动
├── boards/<厂商>/<板>/             L4 board.json 与板级适配（原位保留）
├── port/                           L5 系统移植层（RTOS 适配）公开接口与一致性测试
│   └── <平台>/                     按系统实现
├── firmware/<平台>/<芯片>/<工程>/  L6 芯片与原厂 SDK 层：原厂工程（原位保留）
├── common/                         公共能力：日志、AT 指令、持久存储
├── products/<产品>/product.json    产品功能清单
├── skills/                         分层检查 Skill、总控 Skill、推荐指南 Skill
├── docs/
│   ├── architecture/               六层边界文档、两份清单的职责
│   ├── framework/                  本文
│   ├── skills/                     Skill 清单
│   └── ROADMAP.draft.md            路线草案
├── product/、platforms/            2.x 代码，按层逐步迁出
├── tools/                          构建、校验与测试工具（公共能力：构建校验）
├── tests/                          测试
└── .github/
    ├── CODEOWNERS.draft            按层权限草案（填好维护人后改名生效）
    └── pull_request_template.md    轻 PR 模板（含分层检查）
```

带 `<平台>` 的子目录在第一份对应代码迁入时再建，不提前放空目录。

## 层与目录对照

| 层 | 目录 | 专属 Agent | 检查 Skill | 权限档 |
|---|---|---|---|---|
| L1 应用层（含呈现与交互） | `app/` | L1 应用 Agent | [layer-l1-app](../../skills/layer-l1-app/SKILL.md) | 开放层 |
| L2 核心业务层 | `core/` | L2 核心业务 Agent | [layer-l2-core](../../skills/layer-l2-core/SKILL.md) | 受保护 |
| L3 通信网络层 | `net/`；`net/rtc/` | L3 通信 Agent | [layer-l3-net](../../skills/layer-l3-net/SKILL.md) | 受保护；`net/<平台>/` 为适配层 |
| L4 硬件外设抽象层 | `hal/`、`boards/` | L4 硬件 Agent | [layer-l4-hal](../../skills/layer-l4-hal/SKILL.md) | 零件接口受保护；驱动与板为适配层 |
| L5 系统移植层（RTOS 适配） | `port/` | L5 移植 Agent | [layer-l5-port](../../skills/layer-l5-port/SKILL.md) | 公开接口受保护；`port/<平台>/` 为适配层 |
| L6 芯片与原厂 SDK 层 | `firmware/` | L6 芯片 Agent | [layer-l6-chip](../../skills/layer-l6-chip/SKILL.md) | 适配层；分区改动按受保护 |
| 公共能力 | `common/`、`tools/` | 由改动所在层的 Agent 兼管 | [master-gate](../../skills/master-gate/SKILL.md) | 受保护 |
| 产品清单 | `products/` | L1 应用 Agent | [check-interaction-fallback](../../skills/check-interaction-fallback/SKILL.md)、[check-sdk-and-packaging](../../skills/check-sdk-and-packaging/SKILL.md) | 开放层 |
| 规则本身 | `docs/architecture/`、`docs/framework/`、`skills/`、`.github/` | 总控 Agent | [master-gate](../../skills/master-gate/SKILL.md) | 受保护 |

## 2.x 目录到 3.0 层的对照

2.x 代码先留在原位，按层用轻 PR 逐步搬进 3.0 目录。搬一块、测一块，不一次性大搬家。

| 2.x 位置 | 内容 | 迁往 |
|---|---|---|
| `product/interaction/` | 按键手势、交互适配 | L1 `app/` |
| `product/lua_apps/`、`product/script_apps/`、`product/python_apps/` | 脚本应用 | L1 `app/plugins/` |
| `product/assets/` | 字体、图标、提示音、表情 | L1 `app/`（资源） |
| `product/src/`、`product/include/` 中的界面视图、表情动画、脚本宿主 | 呈现相关 | L1 `app/` |
| `product/src/`、`product/include/` 中的运行时、通话状态与协议、房间、联系人、AI 协议、信令、升级提示 | 业务逻辑 | L2 `core/` |
| `platforms/common/tirtc/`；`platforms/<平台>/` 中的平台客户端、网络管理、TiRTC 接入 | 通信 | L3 `net/` |
| `platforms/<平台>/third_party/tirtc/` | TiRTC 官网包 | L3 `net/rtc/`（来源清单 + 校验） |
| `platforms/common/include/` 中的板级音频、按键、摄像头、文字屏接口 | 零件接口 | L4 `hal/include/` |
| `platforms/<平台>/` 中的按键、媒体采播适配 | 外设适配 | L4 `hal/` 或对应板目录 |
| `platforms/<平台>/` 中的任务、锁、内存、时钟适配 | 系统适配 | L5 `port/<平台>/` |
| `platforms/<平台>/` 中的串口命令、日志、存储 | 公共能力 | `common/` |
| `platforms/<平台>/tools/` 中的原厂构建脚本与 SDK 补丁 | 原厂相关 | L6 `firmware/` 旁的工具目录 |
| `boards/`、`firmware/`、`tools/`、`tests/` | — | 原位保留 |
| `boards/*/*/board.json` 中 `variants` 的交互与布局选项 | 产品选择 | `products/<产品>/product.json` |

迁移时同步更新构建入口和测试，搬迁前后行为不变；每个迁移 PR 只搬一层的一块。

## 每层专属 Agent

**可见上下文的原则**：Agent 读本层的全部内容，加上相邻层的**公开接口**；不读其他层的内部实现。这样每个 Agent 的上下文小而准，不会顺手改到别层。

| Agent | 职责 | 可见上下文 | 可改目录 | 交接方式 |
|---|---|---|---|---|
| 总控 Agent | 判断改动归属哪层；拆成按层的子任务；汇总各层 Skill 结果；定位跨层问题 | 全部文档与 Skill、本次改动清单 | 不改代码；只改 PR 描述，以及经评审的规则文档 | 把子任务交给对应层 Agent，收回后跑 [master-gate](../../skills/master-gate/SKILL.md) |
| L1 应用 Agent | 写应用、页面、交互与降级；维护产品清单 | [01](../architecture/01-L1应用层边界.md)、`app/README.md`、L2 公开接口 | `app/`、`products/` 及其测试 | 需要新意图或新视图数据 → 向 L2 提交跨层接口变更单 |
| L2 核心业务 Agent | 状态机、绑定、房间、通话、AI 会话、通道仲裁 | [02](../architecture/02-L2核心业务层边界.md)、`core/README.md`、两份推荐指南、L3/L4 公开接口 | `core/` 及其测试 | 需要新网络或零件能力 → 向 L3/L4 提交变更单 |
| L3 通信 Agent | 统一读写操作、TiRTC 隔离、媒体处理 | [03](../architecture/03-L3通信网络层边界.md)、`net/README.md`、L4 采播接口、L5 公开接口、TiRTC 官方文档 | `net/` 及其测试 | 需要系统能力 → 向 L5 提交变更单；需要 SDK 改动 → 以开发者身份向 SDK 发布方提需求 |
| L4 硬件 Agent | 零件接口、驱动、`board.json`、板级适配 | [04](../architecture/04-L4硬件外设抽象层边界.md)、`hal/README.md`、目标板清单与硬件资料、L5 公开接口 | `hal/`、`boards/<目标板>/` | 需要系统能力 → 向 L5 提交变更单 |
| L5 移植 Agent | 移植壳接口与各系统实现 | [05](../architecture/05-L5系统移植层边界.md)、`port/README.md`、目标系统原厂文档 | `port/` 及其测试 | 需要原厂工程配合 → 交 L6 |
| L6 芯片 Agent | 原厂工程、工具链、启动、分区 | [06](../architecture/06-L6芯片与原厂层边界.md)、目标板卡指南、原厂文档 | `firmware/<目标工程>/` | 发现上层越界 → 报给总控 Agent |

### 跨层接口变更单

一个 Agent 需要另一层提供新接口时，不自己去改，而是在 PR 描述或 Issue 里写一张变更单，交给那一层的 Agent：

```text
## 跨层接口变更单
- 提出方：L? ；提供方：L?
- 需要什么：输入、输出、错误情况
- 为什么现有接口不够：
- 在哪个线程、多高频率调用：
- 验收：提供方的测试 + 调用方的用例
```

接口先合入（提供方的轻 PR），调用方再用（调用方的轻 PR）。

## 修改权限与审核标准

| 权限档 | 范围 | 审核标准 |
|---|---|---|
| **受保护（核心稳定层）** | `core/`；`net/` 统一接口与 `net/rtc/`；`hal/include/`；`port/` 公开接口；`common/`；规则本身（`docs/architecture/`、`docs/framework/`、`skills/`、`.github/`） | 代码所有者必审；至少两人通过；总控 Skill 全绿；主机测试全绿；AI 生成的改动必须有人审核，不能自审合入；外部贡献先开 Issue 讨论接口 |
| **适配层** | `net/<平台>/`、`hal/drivers/`、`boards/`、`port/<平台>/`、`firmware/` | 本层维护人一人审核；本层 Skill 通过；涉及驱动、音视频、网络时附实板证据 |
| **开放层** | `app/`、`products/`、其余文档 | 一人审核；L1 Skill 通过；涉及交互时交互降级检查通过 |

权限按路径落到 [CODEOWNERS 草案](../../.github/CODEOWNERS.draft)。维护人的 GitHub 用户名或团队名确认后，填入占位并把文件改名为 `CODEOWNERS` 即可生效。

需要仓库管理员在 GitHub 上为 `3.0` 分支配置的保护规则：

- 必须经 PR 合入，必须有代码所有者审核；
- 必需检查为现有的主机测试工作流；
- 禁止强推和删除分支，只允许 Squash 合并。

三点 GitHub 规则要注意：

- 必需审核人数按分支设置，不能按目录区分。受保护档的“至少两人通过”目前靠审核约定和总控 Skill 提醒；需要硬性执行时，再加按路径检查审核人数的工作流。
- 代码所有者按 **PR 目标分支**上的 `CODEOWNERS` 生效，所以放在 `3.0` 分支就管得住向 `3.0` 提的 PR。
- PR 模板只取**默认分支**上的版本。3.0 合入 `main` 之前，向 `3.0` 提 PR 时请手动贴上模板里的“3.0 分层检查”一段。

## 轻 PR 规则

- 一个 PR 只做一件事、只动一层。跨层改动拆成多个 PR，接口先行。
- 3.0 的改动从最新的 `3.0` 切短期分支，PR 目标为 `3.0`；2.x 的修复仍从 `main` 切、目标 `main`。
- 分支命名沿用仓库约定：`feat/`、`fix/`、`docs/`、`chore/` 加主题。
- PR 描述按 [PR 模板](../../.github/pull_request_template.md) 填：改了哪层、跑了哪些 Skill、测试证据、实板验证。
- 提交前先跑 `python3 tools/check_3_0_boundaries.py`，它已列入 `tools/check.sh`，会随主机测试工作流执行。
- 在 Windows 上开发要注意换行：Git 默认把 `.sh` 检出成 CRLF，这时在 WSL 里跑 `tools/check.sh` 会在第 2 行报 `pipefail` 无效。在 WSL 自己的目录里重新克隆即可；仓库补上 `.sh` 固定 LF 的换行规则之前，不要在 Windows 检出目录里直接跑脚本。

## 推荐指南怎么演进

各层边界文档和 `skills/` 里的规则都是**推荐指南**，不是不可动的铁律：

1. **不按指南写的 PR 打回**：检查 Skill 报出“打回”项，作者修改后重新提交。
2. **觉得指南不合理，就提 PR 改指南**：在 PR 模板里勾选“修改规则”，写清现行规则原文、出问题的真实场景（最好附反例）、新规则、会影响哪些 Skill 和已有代码。
3. **评审通过即合入**：改规则的 PR 属于受保护档；合入时同步修改对应的检查 Skill，保证文档和检查一致。
4. **反例回灌**：现场每发现一处检查没拦住的问题，就把复现场景补进本该拦住它的 Skill。

## 一次改动从开始到合入

```text
① 写清目的（Issue 或 PR 描述）
② 总控 Skill 归层：列出改动文件，标出各属哪层
③ 对应层 Agent 只改本层；需要别层接口 → 跨层接口变更单
④ 本层检查 Skill 自检 → 总控 Skill 全链路把关
⑤ 提轻 PR → 代码所有者自动请审 → 审核通过 → Squash 合并
```
