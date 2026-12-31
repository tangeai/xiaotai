# Agent guidance

范围内的可逆操作自行决定。只有操作可能导致数据丢失、需求发生冲突，或必须由用户拍板时，才询问用户。

本文件是所有 AI 开发工具打开本仓库时的统一入口。架构以
[架构产品需求文档 PRD v2.1](docs/framework/architecture/prd-framework-architecture.md) 为准。
协作方式见 [docs/collaboration.md](docs/collaboration.md)，参与方式见 [CONTRIBUTING.md](CONTRIBUTING.md)。

## 3.x 分支

先读本文件、目标目录的 `AGENTS.md`（若有）和对应 skill，再改代码。按[分支、PR 与发布流程](CONTRIBUTING.md#分支pr-与发布流程)选目标线。使用与烧录见 [README.md](README.md)，当前实现见 [ARCHITECTURE.md](ARCHITECTURE.md)。

`product/`、`platforms/` 中的旧运行时与适配代码仍按下文 2.x 规则维护。改动 `product/assets/` 或平台共享依赖前，先查 3.x 构建引用，覆盖所有受影响的工程。

### 七层与目录归属

| 模块 | 目录 | 职责摘要 |
|---|---|---|
| ① 界面与交互 | `app/` | 呈现、输入映射、界面契约消费；不保存权威业务状态 |
| ② 业务 | `core/`（媒体管线与插件按 ④b 约束） | 纯 C 状态机；只调云服务接口与媒体控制口 |
| ③ 会话与资源仲裁 | `common/framework/` 的 `resource_lease.h` 与对应实现 | 五类资源独立租约；旁侧服务，不接管业务流程 |
| ④a 云服务与传输 | `net/` | HTTP、MQTT、可插拔音视频传输、统一数据通道 |
| ④b 独立媒体管线 | `core/media/`、`core/media_plugins/` | 编解码、AEC、抖动缓冲、同步、本地录音与提示音 |
| ⑤ 外设抽象 | `hal/include/`、`hal/src/`、`boards/` | 无芯片细节的逻辑外设与能力表；`board.json` 只写硬件事实 |
| ⑥ 跨芯片外设驱动 | `hal/drivers/` | 按型号注册的控制面驱动 |
| ⑦ 芯片 SDK 与统一芯片接口 | `port/`、`firmware/` | 按能力拆分的可选芯片接口与最小原厂工程 |
| 公共基础 | `common/` | 事件总线与事件目录、能力表、存储、日志、电源管理 |
| 产品清单 | `products/` | `product.json` 只写产品选择，不写芯片或器件型号 |

完整依赖矩阵、六条铁律和接口需求以 PRD 第 1.4、5、6 节为准。目录级规则见各目录 `AGENTS.md`。

### 开源框架铁律

**机制归底座、策略归产品。** 官方默认参考产品「小钛」（`products/companion/`）与社区自定义产品地位平等，使用相同契约和配置入口。

底座包括 `common/`、`core/`、`net/`、`app/ui_core/`、`app/status_panel/`、`app/lua_ui/`、`hal/`、`port/`、`tools/`、`assembly/`、`firmware/`。底座只提供产品中立的通用机制、可配置策略槽位与保守零值默认。禁止硬编码单一产品的交互、接听或功能禁用策略及品牌域名。

`product.json` 遵守零摆设原则。每个字段须有明确语义、消费位置和可验证效果。仅声明、校验或透传却无人使用的字段不得加入。新增策略缺省或取零值时不得擅自开启敏感能力。

按[协作规范](docs/collaboration.md#开源底座与参考产品边界)纠偏。A 级未落地契约立即修正。B 级已有实现、C 级已有主干依赖，先在契约中增加兼容策略槽位，再迁移实现并补异构产品回归，最后收紧门禁，确保小钛默认行为零回退。

### 模块依赖与禁止事项

- 调用关系服从 PRD 模块依赖矩阵。下层不得反向依赖未授权模块；向上只通过事件总线与只读快照通信。
- ①②③ 源码与 `product.json` 不得出现芯片名、原厂 API、RTOS 名或具体器件型号。
- ② 业务只调 ④a 云服务接口，不得自行拼接 HTTP 路径、JSON 请求体或 MQTT Topic。
- 全仓仅 `net/rtc/tirtc/` 允许 `#include` TiRTC 头文件或调用 `TiRtc*`。TiRTC 只负责传输，不做媒体处理。
- ⑥ 层驱动只依赖 ⑦ 统一总线 API、系统/延时基础契约与公共日志，不得 `#include` 原厂 SDK 或 RTOS 头文件。
- ⑤ 层公开头不得泄露原厂 SDK 类型。⑦ 层不得反向依赖 ①–⑥ 或 `common/`。
- `firmware/` 只保留最小启动入口、生成板表挂载与芯片工程配置，不得编写产品 UI、业务编排或媒体流控。
- ① 层与 Lua 只能调用界面契约中已注册的动作，不得操作 HAL 句柄、网络或文件系统。
- 不得为让检查通过而修改规则文件、检查脚本、覆盖率门槛或边界阈值。

### 架构防漂移评审红线（不可豁免）

1. `live_state_t` 不得净增 `bool` 标志位。新增状态须采用显式 `enum` 状态机或拆分为子状态结构体。
2. 禁止向 `common/` 公开头新增跨层函数声明。跨层交互须复用既有契约，或按「接口先于实现」单独提交契约 PR。
3. ② 层 `core/` 禁止新增线协议细节，包括 `json*.h`、协议十六进制命令字、HTTP 状态码重试逻辑以及 `openid`、`wx_` 等云端特定字段。
4. 禁止以任何形式绕过分层边界检查，包括直接引用私有头、跨模块引用 `../*/src/`、在生产代码中引入未列入白名单的 `weak` 符号或跳过受保护政策文件。
5. 实板关键链路替换须「先建后切」。音视频抖动缓冲、丢包隐藏（PLC）等新机制须先独立实现，通过主机回归与实板 A/B 验收后，方可关闭或切换既有保底机制。

### 协作流程

1. 一个议题对应一个短分支，从最新目标线创建，PR 投回同一分支。`3.0` 收口缺陷修复、必要测试和 3.0 文档修正。`3.1` 接收新功能、新板、新芯片和新驱动。3.x 议题和 PR 各用唯一的匹配版本标签。
2. 不直接推送长期分支。合并前变基到最新目标分支并重跑检查。受保护路径须加 `interface-change`，由代码所有者批准。AI 不得自审或自行合并。
3. 一个 PR 只做一件事。跨层公开接口、受保护路径或依赖规则的改动，先单独提接口 PR；必要时附 ADR。接口合入后再提实现 PR。
4. 需要其他模块提供新能力时，停止越界修改，在 PR 或 issue 中提交跨层接口变更单：提出方、提供方、输入输出与错误码、调用线程与频率、验收标准。
5. 分支命名沿用 `feat/`、`fix/`、`docs/`、`chore/`。
6. `2.1` 紧急修复从最新 `2.1` 切分支，向 `2.1` 提交 PR，必要时再挑到 `3.0`。不要创建或使用 `develop`。
7. `main` 是默认发布线，禁止贡献者直接向其提 PR。仅维护者从已验证的 `3.0` 同步发布。[主分支检查](.github/workflows/reject-main-pr.yml)要求发版 PR 带 `release` 标签。

受保护路径包括：`AGENTS.md`、各目录 `AGENTS.md`、`skills/`、`docs/framework/architecture/`、`docs/adr/`、跨层公开头与 Schema。这些改动必须单独 PR，并由代码所有者批准。

### 提交前必须运行

提 PR 与每次追加评审修改前，先同步并自查。以下以 `3.0` 为例，其他开发线替换为实际目标分支。

```bash
git fetch origin 3.0
python3 tools/check_pr_ready.py --base origin/3.0
```

全量回归与必过门禁：

```bash
bash tools/check.sh
python3 tools/check_3_0_boundaries.py
python3 tools/build.py --validate
```

按改动范围追加：

```bash
python3 tools/check_port_contract.py
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
```

When changing behavior or fixing a defect, read [`tests/README.md`](tests/README.md)
and use a red-green loop through the affected public interface. Add or strengthen
a regression test that fails before the implementation change, register it in
`tools/check.sh`, and run `bash tools/check.sh` before completion.

For documentation-only changes or mechanical refactors that preserve behavior, state
which existing tests cover the change instead of adding a tautological test.

### 验证状态

交付说明只能使用下列状态，并附命令或记录：

| 状态 | 含义 |
|---|---|
| 主机或 CI 已验证 | 主机测试或 CI 检查已通过 |
| 已编译 | 目标板或目标平台固件已完整构建 |
| 已实板验证 | 已在指定板卡上完成对应实板步骤并留下证据 |
| 待实板验证 | 编译或主机检查已完成，实板步骤尚未执行 |

编译通过只可记为「已编译」。不得把编译通过写成实板通过。

### 规则本身

`AGENTS.md`、`skills/`、`docs/framework/architecture/`、`docs/adr/` 的修改必须单独开 PR，由代码所有者批准。
认为规则不合理时，另提改规则 PR，写清现行条文、出问题的场景和新条文。实现 PR 不得顺手改规则。

### 详细规则入口

| 要做的事 | 先读 |
|---|---|
| 总控归层与跨层检查 | [skills/master-gate](skills/master-gate/SKILL.md) |
| 第一次使用、选硬件功能和页面 | [first-use](skills/first-use/SKILL.md) |
| ① 界面与交互、产品界面 | [app/AGENTS.md](app/AGENTS.md)、[layer-l1-app](skills/layer-l1-app/SKILL.md)、[product-ui](skills/product-ui/SKILL.md) |
| ② 业务 | [core/AGENTS.md](core/AGENTS.md)、[layer-l2-core](skills/layer-l2-core/SKILL.md) |
| ③ 仲裁与串行调度 | [guide-call-arbitration](skills/guide-call-arbitration/SKILL.md)、[guide-serial-scheduling](skills/guide-serial-scheduling/SKILL.md) |
| ④a 云服务与传输 | [net/AGENTS.md](net/AGENTS.md)、[layer-l3-net](skills/layer-l3-net/SKILL.md) |
| ⑤⑥ 外设、驱动与新板 | [hal/AGENTS.md](hal/AGENTS.md)、[boards/AGENTS.md](boards/AGENTS.md)、[layer-l4-hal](skills/layer-l4-hal/SKILL.md)、[new-peripheral-driver](skills/new-peripheral-driver/SKILL.md) |
| ⑦ 新芯片与移植 | [port/AGENTS.md](port/AGENTS.md)、[firmware/AGENTS.md](firmware/AGENTS.md)、[port-new-chip](skills/port-new-chip/SKILL.md) |
| 公共基础 | [common/AGENTS.md](common/AGENTS.md) |
| 协作与 ADR | [docs/collaboration.md](docs/collaboration.md)、[CONTRIBUTING.md](CONTRIBUTING.md)、[分层协作框架](docs/framework/分层目录与Agent-Skill协作框架.md)、[docs/adr](docs/adr/README.md) |
| Skill 清单 | [docs/skills/Skill清单与推荐指南总览.md](docs/skills/Skill清单与推荐指南总览.md) |

## 固件通用要求与 `2.1` 维护

Before starting a `2.1` maintenance task, read the
[branch, PR, and release workflow](CONTRIBUTING.md#分支pr-与发布流程).
Start a short-lived branch from the latest upstream `2.1`, preserve existing
uncommitted work, and submit a focused PR to `2.1`. Do not create or use
`develop` as a development or integration branch.

Verify the merged commit before tagging or releasing. Retain the board-specific build and HIL gates.

After a PR merges, verify that the local branch tip is the PR's merged head
or is already reachable from the target branch, then delete the local PR
branch before handoff. Preserve any additional commits and worktree changes.

When the user asks for “检查” or a general project check without a scope, follow
[the unified check workflow](CONTRIBUTING.md#统一检查约定) and cover every category
in the rule index. For a scoped request, check that scope and affected dependencies.
Report passed, failed, pending, and not-applicable checks with evidence.

When adding a board or changing media behavior or buffering parameters, read
[the cross-board media policy](docs/product/MEDIA_CONTRACT.md#跨板策略一致性).
Select policy by business, reuse the common implementation on every board, and
limit board overrides to resource budgets.

Add each adapter to the same behavior
replays in `tools/tests/test_media_queue_policy.py`; policy changes require all
affected board builds. Keep unverified hardware outcomes explicit.

When adding a board, changing project layout, or editing build dispatch, read
[the architecture](ARCHITECTURE.md) first. Register hardware in
`boards/<vendor>/<board>/board.json`, then run:

```bash
python3 tools/build.py --validate
python3 -m unittest discover -s tools/tests -v
```

Keep ESP-IDF and Beken as separate SDK projects. Reuse product behavior through
stable C interfaces and platform adapters. Keep GPIO, buses, DMA, clocks, power
sequencing, and peripherals in board/platform code.

During migration, preserve
the existing project directories and use `tools/build.py` as the only new
cross-platform dispatch interface.

Treat a board manifest as build metadata, not hardware proof. Hardware claims
belong in the referenced Hardware IR or probe report and retain their evidence
grade. A build selects exactly one board and one variant.

Before building, packaging, creating or editing a GitHub Release, or replacing
online assets, read [firmware versions and releases](CONTRIBUTING.md#固件版本与发布).

For tag creation, release notes, assets, or download-link changes, also read
[the unified release policy](docs/development/release-policy.md) and use its
public naming rules and completion checks.

Native build scripts and board
guides define artifact paths; the rule index in
[CONTRIBUTING.md](CONTRIBUTING.md#约束规则索引) identifies each other authority.

When delivering local firmware, export packages to the fixed
[local candidate directory](docs/development/release-policy.md#本地固件产物).
Link that directory in the handoff and keep temporary logs under `.local/`.

When adding tooling, follow the [tool directory rules](CONTRIBUTING.md#工具目录).
Keep investigation-specific scripts and captures under `.local/diagnostics/`.

When drafting or editing release notes, use the
[bilingual release template](.github/release_notes_template.md) and follow
[the release-note rules](CONTRIBUTING.md#发布说明模板).

Verify board-specific changes against an explicit baseline and publish matching
Chinese and English sections, including unresolved issues and validation scope.

### 交互与房间分配

修改交互前先读[交互能力与策略](docs/product/PRODUCT_INTERACTION_PROFILES.md)和[房间分配刷新](docs/product/PRODUCT_INTERACTION_PROFILES.md#64-房间分配刷新)。业务状态由运行时维护，交互层发出意图并呈现快照。

- **2.x 旧工程**。使用 [product/interaction/](product/interaction/README.md) 的工程在板卡变体中明确交互与布局档位。实体快捷键和首页电话键直拨平台顺序首位微信联系人，无联系人时提示授权。除 MQTT 通知外，`touch-full` 打开房间页、`display-key` 或 `headless-key` 未连接时长按 PTT 可刷新房间分配。
- **3.0 共享工程**。按 `products/<id>/product.json`、界面契约和产品交互规约核对动作。除 MQTT 分配变更通知和打开多人对讲页外，只有产品显式映射入房键且设备未连接房间时，才由该按键触发分配刷新。不得将旧工程的长按 PTT 规则写成框架默认行为。
- **小钛参考产品**。按[交互规约](products/companion/INTERACTION_SPEC.md)验收。首页电话按联系人数量分别进入授权、详情或通讯录，实体快捷键优先语音呼叫首位有效微信联系人。[默认清单](products/companion/product.json)未绑定待机按键入房。
