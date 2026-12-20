# 小钛 3.0 架构入口

你正在看 `3.0` 分支。架构唯一基准是
[架构产品需求文档 v2.1](docs/framework/architecture/prd-framework-architecture.md)。
所有 AI 开发工具先读根目录 [AGENTS.md](AGENTS.md)。

2.x 的使用、烧录和发布说明仍以根目录 [README.md](README.md) 与 [ARCHITECTURE.md](ARCHITECTURE.md) 为准。

## 目标

换产品只改 `product.json`，换外设只改 `board.json`，只改界面发 `ui.bin`，换芯片只换最底层。
模块调用服从 PRD 依赖矩阵，而不是旧的「只能调用下一层」六层口令。

## 七层与公共基础

| 模块 | 目录 | 先读 |
|---|---|---|
| ① 界面与交互 | `app/` | [app/AGENTS.md](app/AGENTS.md) |
| ② 业务 | `core/` | [core/AGENTS.md](core/AGENTS.md) |
| ③ 会话与资源仲裁 | 过渡期见 `common/framework/` | [common/AGENTS.md](common/AGENTS.md) |
| ④a 云服务与传输 | `net/` | [net/AGENTS.md](net/AGENTS.md) |
| ④b 独立媒体管线 | 过渡期见 `core/media/` | [PRD 第 5.5 节](docs/framework/architecture/prd-framework-architecture.md) |
| ⑤ 外设抽象 | `hal/`、`boards/` | [hal/AGENTS.md](hal/AGENTS.md) |
| ⑥ 跨芯片外设驱动 | `hal/drivers/` | [new-peripheral-driver](skills/new-peripheral-driver/SKILL.md) |
| ⑦ 芯片 SDK 与统一芯片接口 | `port/`、`firmware/` | [port/AGENTS.md](port/AGENTS.md) |
| 公共基础 | `common/` | [common/AGENTS.md](common/AGENTS.md) |

## 协作

- 一个 issue 一个短分支，PR 目标为 `3.0`，不直接推送 `3.0`。
- 跨层接口或规则改动先单独 PR，必要时附 [ADR](docs/adr/README.md)。
- 提交前运行 `bash tools/check.sh`、`python3 tools/check_3_0_boundaries.py`、`python3 tools/build.py --validate`。
- 详细流程见 [分层协作框架](docs/framework/分层目录与Agent-Skill协作框架.md)。

## 文档

| 文档 | 内容 |
|---|---|
| [PRD v2.1](docs/framework/architecture/prd-framework-architecture.md) | 架构唯一基准 |
| [架构需求与评审目录](docs/framework/architecture/README.md) | PRD、评审报告与架构图 |
| [ADR](docs/adr/README.md) | 架构决策记录 |
| [Skill 清单](docs/skills/Skill清单与推荐指南总览.md) | 各模块检查 Skill |
| [新芯片接入](docs/framework/porting-new-chip.md) | ⑦ 层接入步骤 |
| [旧六层文档](docs/architecture/00-六层架构总览与公共能力.md) | 历史参考，已被 PRD v2.1 取代 |

## 在自己的板上构建

```bash
git fetch origin
git switch -c feat/your-topic origin/3.0
python3 tools/build.py --list-boards
python3 tools/build.py --board <板卡 ID>
```

编译和烧录按 `docs/boards/` 里对应的板卡指南。构建成功只记「已编译」；未做实板步骤时记「待实板验证」。
