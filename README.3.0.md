# 小钛 3.0 架构入口

> **已被取代（2026-12-19）**：自 2026-12-19 起，xiaotai 架构以 [架构产品需求文档 v2.1](docs/framework/architecture/prd-framework-architecture.md) 为唯一基准。本文按旧「六层架构」编写，仅供历史参考；与新文档冲突时以新文档为准。完整改写将在 P0 代码拆分时同步完成。

> 你正在看 `3.0` 分支。2.x 的使用、烧录和发布说明仍以根目录 `README.md` 与 `ARCHITECTURE.md` 为准；3.0 的最新目标架构、模块依赖矩阵与路线图请直接阅读 [架构产品需求文档 v2.1](docs/framework/architecture/prd-framework-architecture.md)（[架构需求与评审目录](docs/framework/architecture/README.md)）。以下旧「六层架构」说明保留作历史参考。

## 愿景

**任何一块开发板拿过来，都能把小钛跑起来。**

落到工程上就是一句话：**改一处应用，同一级别的所有设备同步生效。** 为此，3.0 把固件拆成从上到下六层，每层边界写死、每层配一个专属 Agent 和一个检查 Skill，再由一个总控 Skill 把关全链路。

## 六层全景

```mermaid
flowchart TB
    L1["L1 应用层（含呈现与交互）<br/>原生 C 应用 · LVGL 渲染 · 按键/触摸/语音 · 脚本为可选插件<br/>app/"]
    L2["L2 核心业务层（纯 C）<br/>状态机 · 激活绑定 · 房间 · 通话 · AI 会话 · 手机式通道仲裁<br/>core/"]
    L3["L3 通信网络层<br/>HTTP / WebSocket / MQTT 统一读写 · TiRTC 隔离（官网取包）<br/>net/"]
    L4["L4 硬件外设抽象层<br/>零件接口与驱动 · board.json · Builder 适配<br/>hal/ · boards/"]
    L5["L5 系统移植层（RTOS 适配）<br/>极薄移植壳 · 隔离 FreeRTOS / Armino / 移芯 / Linux<br/>port/"]
    L6["L6 芯片与原厂 SDK 层<br/>原厂 SDK · 工具链 · 启动 · 分区<br/>firmware/"]
    C["公共能力（贯穿各层）<br/>日志 · AT 指令 · 持久存储 · 构建校验<br/>common/ · tools/"]

    L1 -->|意图| L2
    L2 -->|会话与消息| L3
    L2 -->|零件操作| L4
    L3 --> L5
    L4 --> L5
    L5 --> L6
    C -.-> L1
    C -.-> L2
    C -.-> L3
    C -.-> L4
```

上层只管调用，下层只管实现。依赖只向下；下层有事只投递事件给上层。详见 [六层总览](docs/architecture/00-六层架构总览与公共能力.md)。

## 硬件分级

| 级别 | 典型芯片与板 | 能力画像 |
|---|---|---|
| **T1 极简小内存** | C3、利尔达、百里 级 | 内存很小；无屏或小屏；按键或语音交互；语音通话与 AI 语音 |
| **T2 主流彩屏与常规摄像头** | S3、BK 级 | 有外部内存；彩屏、触摸、常规摄像头；实时画面与视频通话 |
| **T3 高性能硬解** | P4 及以上、Linux | 带 H.264 硬件编解码；大屏与高清视频 |

同一级别的设备跑同一套应用。每块板仍要按实测过检查，级别只是选型起点。

## 快速上手

| 你要做什么 | 先读 | 改哪里 | 跑哪个 Skill |
|---|---|---|---|
| 写一个应用或改界面 | [L1 边界](docs/architecture/01-L1应用层边界.md) | `app/`、`products/` | [layer-l1-app](skills/layer-l1-app/SKILL.md)、[交互降级](skills/check-interaction-fallback/SKILL.md) |
| 改通话、AI、房间等业务 | [L2 边界](docs/architecture/02-L2核心业务层边界.md) | `core/` | [layer-l2-core](skills/layer-l2-core/SKILL.md)、[通道占用](skills/guide-call-arbitration/SKILL.md)、[串行调度](skills/guide-serial-scheduling/SKILL.md) |
| 改网络或实时音视频 | [L3 边界](docs/architecture/03-L3通信网络层边界.md) | `net/` | [layer-l3-net](skills/layer-l3-net/SKILL.md)、[SDK 与打包](skills/check-sdk-and-packaging/SKILL.md) |
| 接一块新开发板 | [L4 边界](docs/architecture/04-L4硬件外设抽象层边界.md)、[两份清单](docs/architecture/07-board与product配置职责说明.md) | `boards/`、`hal/` | [layer-l4-hal](skills/layer-l4-hal/SKILL.md) |
| 移植新系统或新芯片 | [L5 边界](docs/architecture/05-L5系统移植层边界.md)、[L6 边界](docs/architecture/06-L6芯片与原厂层边界.md) | `port/`、`firmware/` | [layer-l5-port](skills/layer-l5-port/SKILL.md)、[layer-l6-chip](skills/layer-l6-chip/SKILL.md) |
| 提交 PR 前 | [分层协作框架](docs/framework/分层目录与Agent-Skill协作框架.md) | — | [master-gate](skills/master-gate/SKILL.md) |

**拉取 3.0 在自己的板上跑起来**：3.0 初版是文档、目录骨架和检查 Skill，代码仍是 2.x 现有代码。

```bash
git fetch origin
git switch -c 3.0 origin/3.0
python3 tools/build.py --list-boards
python3 tools/build.py --board <板卡 ID>
```

编译和烧录按 `docs/boards/` 里对应的板卡指南。跑不起来时，让 AI 按 [master-gate](skills/master-gate/SKILL.md) 的“定位跨层故障”一节找首个断口，再把结果反馈到仓库。

## 文档索引

| 文档 | 内容 |
|---|---|
| [00 六层架构总览与公共能力](docs/architecture/00-六层架构总览与公共能力.md) | 六层定义、公共能力、硬件分级、交互降级、版本口径、2.x 对照 |
| [01 L1 应用层边界](docs/architecture/01-L1应用层边界.md) | 应用、界面、交互、脚本插件 |
| [02 L2 核心业务层边界](docs/architecture/02-L2核心业务层边界.md) | 状态机、绑定、通话、AI、通道仲裁、纯 C |
| [03 L3 通信网络层边界](docs/architecture/03-L3通信网络层边界.md) | 统一读写操作、TiRTC 隔离与官网取包 |
| [04 L4 硬件外设抽象层边界](docs/architecture/04-L4硬件外设抽象层边界.md) | 零件接口、驱动、`board.json`、Builder 适配 |
| [05 L5 系统移植层边界](docs/architecture/05-L5系统移植层边界.md) | 极薄移植壳、逻辑优先级、一致性测试 |
| [06 L6 芯片与原厂 SDK 层边界](docs/architecture/06-L6芯片与原厂层边界.md) | 原厂工程、版本锁定、补丁、分区 |
| [07 board.json 与 product.json 职责](docs/architecture/07-board与product配置职责说明.md) | 两份清单的分工、示例、校验规则、官网链路衔接 |
| [分层目录与 Agent、Skill 协作框架](docs/framework/分层目录与Agent-Skill协作框架.md) | 目录树、2.x 对照、每层 Agent、权限与审核、轻 PR |
| [Skill 清单与推荐指南总览](docs/skills/Skill清单与推荐指南总览.md) | 全部 Skill 的触发、输入输出与拦截规则 |
| [路线草案](docs/ROADMAP.draft.md) | 3.0 → 3.1 → 3.2 → 4.0 |
| [CODEOWNERS 草案](.github/CODEOWNERS.draft) | 按层的代码所有者 |
| [PR 模板](.github/pull_request_template.md) | 含 3.0 分层检查 |

## 协作规则

- **轻 PR、小步推进**：一个 PR 只做一件事、只动一层；跨层改动拆开，接口先行。3.0 改动的 PR 目标为 `3.0`。
- **按层设权限**：核心稳定层（核心业务、通信统一接口与 TiRTC 隔离、零件接口、移植壳接口、公共能力、规则本身）受保护，必须由代码所有者审核；适配层与开放层按层维护人审核。
- **推荐指南可演进**：各层规则都是推荐指南。不按指南的 PR 打回；觉得指南不合理，就提 PR 改指南，写清现行条文、出问题的场景和新条文，评审通过即合入，对应检查同步更新。
- **两条硬约束**：核心业务层只用原生 C；TiRTC SDK 一律从官网下载，不私改、不私下打包外发。
