# 分层目录与协作框架

[3.0 入口](../../README.3.0.md) · [AGENTS.md](../../AGENTS.md) · [PRD v2.1](architecture/prd-framework-architecture.md) · [Skill 清单](../skills/Skill清单与推荐指南总览.md) · [ADR](../adr/README.md) · [代码所有者](../../.github/CODEOWNERS) · [PR 模板](../../.github/pull_request_template.md)

本文说明 3.0 代码放哪个目录、跨层如何改接口、静态门禁与例外台账如何执行，以及提交前跑哪些检查。
架构唯一基准是 [PRD v2.1](architecture/prd-framework-architecture.md)，全仓统一按七层模块（① ② ③ ④a ④b ⑤ ⑥ ⑦）加公共基础执行。

## 3.0 目录树

```text
xiaotai/（3.0 分支）
├── AGENTS.md                       所有 AI 工具的统一入口
├── app/                            ① 界面与交互
├── core/                           ② 业务；core/media/ 过渡承载 ④b
├── net/                            ④a 云服务与传输
│   └── rtc/tirtc/                  唯一允许使用 TiRTC SDK 的目录
├── hal/                            ⑤ 外设抽象；hal/drivers/ 为 ⑥ 驱动
├── boards/<厂商>/<板>/             board.json 与板级硬件事实
├── port/                           ⑦ 统一芯片接口与移植
├── firmware/<平台>/<芯片>/<工程>/  ⑦ 最小原厂工程
├── common/                         公共基础；仲裁过渡实现可在 framework/
├── products/<产品>/product.json    产品功能清单
├── skills/                         分层检查与专项 Skill
├── docs/framework/architecture/    架构基准
├── docs/adr/                       架构决策记录
├── product/、platforms/            2.x 代码，按模块逐步迁出
├── tools/                          构建、校验与测试工具
├── tests/                          测试
└── .github/
    ├── CODEOWNERS                  按层代码所有者（受保护路径由仓库主人审批）
    └── pull_request_template.md    轻 PR 模板（含分层检查）
```

## 模块与目录对照

| 模块 | 目录 | 规则入口 | 检查 Skill |
|---|---|---|---|
| ① 界面与交互 | `app/` | [app/AGENTS.md](../../app/AGENTS.md) | [layer-l1-app](../../skills/layer-l1-app/SKILL.md)、[product-ui](../../skills/product-ui/SKILL.md) |
| ② 业务 | `core/` | [core/AGENTS.md](../../core/AGENTS.md) | [layer-l2-core](../../skills/layer-l2-core/SKILL.md) |
| ③ 资源仲裁 | 过渡期 `common/framework/` | [common/AGENTS.md](../../common/AGENTS.md) | [guide-call-arbitration](../../skills/guide-call-arbitration/SKILL.md) |
| ④a 云服务与传输 | `net/` | [net/AGENTS.md](../../net/AGENTS.md) | [layer-l3-net](../../skills/layer-l3-net/SKILL.md) |
| ④b 独立媒体管线 | 过渡期 `core/media/` | [core/AGENTS.md](../../core/AGENTS.md) | 媒体处理不得留在 ④a |
| ⑤ 外设抽象 | `hal/include/`、`hal/src/`、`boards/` | [hal/AGENTS.md](../../hal/AGENTS.md)、[boards/AGENTS.md](../../boards/AGENTS.md) | [layer-l4-hal](../../skills/layer-l4-hal/SKILL.md) |
| ⑥ 跨芯片外设驱动 | `hal/drivers/` | [hal/AGENTS.md](../../hal/AGENTS.md) | [new-peripheral-driver](../../skills/new-peripheral-driver/SKILL.md) |
| ⑦ 芯片 SDK 与移植 | `port/`、`firmware/` | [port/AGENTS.md](../../port/AGENTS.md)、[firmware/AGENTS.md](../../firmware/AGENTS.md) | [layer-l5-port](../../skills/layer-l5-port/SKILL.md)、[layer-l6-chip](../../skills/layer-l6-chip/SKILL.md)、[port-new-chip](../../skills/port-new-chip/SKILL.md) |
| 公共基础 | `common/` | [common/AGENTS.md](../../common/AGENTS.md) | [master-gate](../../skills/master-gate/SKILL.md) |
| 产品清单 | `products/` | [product-ui](../../skills/product-ui/SKILL.md) | [check-interaction-fallback](../../skills/check-interaction-fallback/SKILL.md) |
| 规则本身 | `AGENTS.md`、`skills/`、`docs/framework/architecture/`、`docs/adr/`、`tools/check_3_0_boundaries.py`、`tools/3_0_boundary_exceptions.json` | [AGENTS.md](../../AGENTS.md) | 单独 PR，代码所有者批准 |

## 静态边界门禁与存量例外台账

`tools/check_3_0_boundaries.py` 按 PRD v2.1 第 1.4 节模块依赖矩阵与第 6 节六条铁律（CR-01～CR-06、FR-HAL-03）执行静态门禁：

- **头文件判层与白名单矩阵**：以头文件实际所在目录判层（`app/contract/` 为界面契约、`app/` 为 ①、`core/media/` 为 ④b、`core/` 其余为 ②、`common/` 为公共基础且 `framework.h` 维持归公共基础、`net/rtc/tirtc/` 为 TiRTC 薄适配、`net/` 其余为 ④a、`hal/drivers/` 为 ⑥、`hal/` 其余为 ⑤、`port/include/` 为 ⑦ 公开、`port/` 其余为 ⑦ 私有、`firmware/` 为启动装配、`boards/` 为 ⑤ 板级），解析相对路径 `#include` 后按白名单判定；未列出即禁止。`port/http.h`、`port/mqtt.h` 仅限 ④a 使用；② 仅允许引用 ④a 云服务公开头（`net/api/include/` 下如 `cloud_service.h`），禁止引用 `net.h`、`presence.h`、`discovery.h`、`net/rtc/` 等 ④a 底层头；混合头按头按层裁定：`xiaotai/media.h` 允许 ② 使用、禁止 ④a 使用，`xiaotai/api.h` 仅在头文件级禁止 ② 使用。
- **取消 `firmware/` 整体豁免**：启动装配仅按路径模式许可，不记入台账——`firmware/**/generated/xiaotai_board_gen.c` 须带生成器精确横幅（其内容真实性依赖 `python3 tools/generate_3_0_config.py --all --check` 交叉验证），且只允许引用 `board_ops.h` 和 `hal/drivers` 公开头；`firmware/**/main/main.c` 入口只允许引用 SDK 头、⑦ 公开非网络头、芯片中立入口 `xiaotai/app_start.h` 和过渡兼容入口 `xiaotai/esp_app.h`（拆分后删除）。
- **受控存量例外台账（`tools/3_0_boundary_exceptions.json`）**：存量越界按“规则 + 文件路径 + 引用目标头或符号 + 出现次数”精确登记（不用行号，禁止通配），2.x 遗留工程及旧板适配目录按目录、**按规则**登记（不做跨规则豁免，零发现的休眠目录判过期），两块手写板 `board.c` 登记入账。每条须写明理由、迁移 issue（非引导台账禁止“待建”，不得写 `169`）与删除条件。
- **受信基线、只减不增与 CI 权威**：检查器通过 `git show origin/3.0:tools/3_0_boundary_exceptions.json` 读取目标分支基线，不认同一 PR 内的自改基线；只许删减条目或下调 `count`，禁止新增、增长、等量替换、重引入已退役条目及篡改同键条目的 `issue`/`reason`/`remove_when`；存量清除、次数减少或目录条目无同规则发现后未同步更新台账即判失败。台账受 `.github/CODEOWNERS` 与 `tools/github_guardrails.py` 保护。**CI 是唯一权威，本地结果仅供参考**（浅克隆缺失 `origin/3.0` 时检查器只读 `git fetch` 获取目标基线，`3.0` 分支推送触发时以 `HEAD` 自身为基线）。
- **已知缺口（待裁定挂起项）**：以下事项对应回归测试暂保持挂起，检查器暂不判，待后续专项裁定后收紧：① Lua 运行时越权（由主机 Lua 沙箱测试覆盖）；② `framework.h` 内 ③ 仲裁误用与公共只读查询（待拆出独立头）；③ ⑥ 使用 `port/log.h`；④ ④a 直接引用 ⑤ `hal.h`；⑤ ①② 使用 ⑦ 非网络基础头的细化清单；⑥ 模块级 `tests/` 目录（仅限 `<顶层>/tests/` 与 `<顶层>/<模块>/tests/`，不适用于 `firmware/`、`boards/` 及 `src/tests/`）内主机替身与测试代码的扫描范围；⑦ ⑤ 公开头中以 `void*` 承载原厂句柄的判据（显式原厂 SDK 类型名已由 FR-HAL-03 强制拦截）；⑧ 桌面仿真样例在 `firmware/` 下的长期归属（跟踪 `#180`）。

## 协作规则

- 一个 issue 一个短分支，从最新 `3.0` 创建，PR 目标为 `3.0`。不直接推送 `3.0`。
- `2.1` 紧急修复提到 `2.1`。`main` 只用于已发布稳定版。完整约定见 [docs/collaboration.md](../collaboration.md)。
- 合并前变基到最新 `3.0` 并重跑检查。
- 跨层公开接口、受保护路径或依赖规则先单独提接口 PR，必要时附 [ADR](../adr/README.md)，合并后再提实现 PR。
- 需要其他模块提供新能力时，提交跨层接口变更单，不直接改对方目录。
- 规则文件的修改必须单独 PR。不得为让检查通过而改规则、检查脚本或放宽阈值。

跨层接口变更单至少写明：提出方、提供方、变更边界、输入输出与错误码、语义化版本影响、调用线程与频率、验收标准。

## 提交前检查

```bash
bash tools/check.sh
python3 tools/check_3_0_boundaries.py
python3 tools/build.py --validate
```

验证状态只使用：主机或 CI 已验证、已编译、已实板验证、待实板验证。

## 规则怎么演进

1. 不按现行规则写的 PR 打回。
2. 认为规则不合理，单独提改规则 PR，写清现行条文、出问题的场景和新条文。
3. 评审通过并合入后，同步更新对应 Skill 与检查说明。

权限按路径落到 [CODEOWNERS](../../.github/CODEOWNERS)。分支保护里打开“必须由代码所有者审核”后生效。
