# 分层目录与协作框架

[3.0 入口](../../README.3.0.md) · [AGENTS.md](../../AGENTS.md) · [PRD v2.1](architecture/prd-framework-architecture.md) · [Skill 清单](../skills/Skill清单与推荐指南总览.md) · [ADR](../adr/README.md) · [代码所有者](../../.github/CODEOWNERS) · [PR 模板](../../.github/pull_request_template.md)

本文说明 3.0 代码放哪个目录、跨层如何改接口、提交前跑哪些检查。
架构唯一基准是 [PRD v2.1](architecture/prd-framework-architecture.md)。旧六层协作写法已被取代。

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
| 规则本身 | `AGENTS.md`、`skills/`、`docs/framework/architecture/`、`docs/adr/` | [AGENTS.md](../../AGENTS.md) | 单独 PR，代码所有者批准 |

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
