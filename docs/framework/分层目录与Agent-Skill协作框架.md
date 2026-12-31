# 分层目录与协作框架

[3.0 架构入口](../../ARCHITECTURE.md) · [AGENTS.md](../../AGENTS.md) · [PRD v2.1](architecture/prd-framework-architecture.md) · [Skill 清单](../skills/Skill清单与推荐指南总览.md) · [ADR](../adr/README.md) · [代码所有者](../../.github/CODEOWNERS) · [PR 模板](../../.github/pull_request_template.md)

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
├── firmware/<平台>/app/            ⑦ 共享工程入口
├── assembly/                       装配入口与模块连接
├── common/                         公共基础，③ 仲裁实现在 framework/
├── products/<产品>/product.json    产品功能清单
├── skills/                         分层检查与专项 Skill
├── docs/framework/architecture/    架构基准
├── docs/adr/                       架构决策记录
├── product/                        2.x 产品运行时，assets/ 含共享资源
├── platforms/                      2.x 平台适配与部分共享依赖
├── tools/                          构建、校验与测试工具
├── tests/                          测试
└── .github/
    ├── CODEOWNERS                  按层代码所有者（受保护路径由代码所有者审批）
    └── pull_request_template.md    轻 PR 模板（含分层检查）
```

### 定位现有实现

- ESP-IDF、Beken、Linux 分别从 [firmware/esp-idf/app/](../../firmware/esp-idf/app/)、[firmware/beken/app/](../../firmware/beken/app/) 和 [firmware/linux/app/](../../firmware/linux/app/) 进入。各平台按板卡清单选择配置。[BR28 最小工程](../../firmware/byle/app/README.md)用于启动验证，尚未注册板卡。
- [assembly/live_start.c](../../assembly/live_start.c) 通过公开接口连接模块。原厂工程只保留启动、板表和工程配置。维护 2.x 时先核对[独立 S3 工程](../../firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/ARCHITECTURE.md)和板卡 ID。
- 迁移前查实际构建引用。例如，[媒体管线](../../core/media/CMakeLists.txt)仍嵌入 [product/assets/ 下的铃声](../../product/assets/audio/rings/embed.cmake)，[Linux 工程](../../firmware/linux/app/CMakeLists.txt)仍引用 `platforms/common/include/`。
- `app/contract/` 和 `docs/framework/ui-contract/` 是预留的受保护路径。当前[界面契约](../../common/framework/include/xiaotai/ui_contract.h)和[资源租约](../../common/framework/include/xiaotai/resource_lease.h)位于公共框架。④b 仍在 `core/media/` 和 `core/media_plugins/`，独立媒体目录是规划目标。

## 模块与目录对照

| 模块 | 目录 | 规则入口 | 检查 Skill |
|---|---|---|---|
| ① 界面与交互 | `app/` | [app/AGENTS.md](../../app/AGENTS.md) | [layer-l1-app](../../skills/layer-l1-app/SKILL.md)、[product-ui](../../skills/product-ui/SKILL.md) |
| ② 业务 | `core/` 中除媒体管线和分析插件外的业务目录 | [core/AGENTS.md](../../core/AGENTS.md) | [layer-l2-core](../../skills/layer-l2-core/SKILL.md) |
| ③ 资源仲裁 | 过渡期 `common/framework/` | [common/AGENTS.md](../../common/AGENTS.md) | [guide-call-arbitration](../../skills/guide-call-arbitration/SKILL.md) |
| ④a 云服务与传输 | `net/` | [net/AGENTS.md](../../net/AGENTS.md) | [layer-l3-net](../../skills/layer-l3-net/SKILL.md) |
| ④b 独立媒体管线 | `core/media/`、`core/media_plugins/` | [core/AGENTS.md](../../core/AGENTS.md) | 媒体处理不得留在 ④a |
| ⑤ 外设抽象 | `hal/include/`、`hal/src/`、`boards/` | [hal/AGENTS.md](../../hal/AGENTS.md)、[boards/AGENTS.md](../../boards/AGENTS.md) | [layer-l4-hal](../../skills/layer-l4-hal/SKILL.md) |
| ⑥ 跨芯片外设驱动 | `hal/drivers/` | [hal/AGENTS.md](../../hal/AGENTS.md) | [new-peripheral-driver](../../skills/new-peripheral-driver/SKILL.md) |
| ⑦ 芯片 SDK 与移植 | `port/`、`firmware/` | [port/AGENTS.md](../../port/AGENTS.md)、[firmware/AGENTS.md](../../firmware/AGENTS.md) | [layer-l5-port](../../skills/layer-l5-port/SKILL.md)、[layer-l6-chip](../../skills/layer-l6-chip/SKILL.md)、[port-new-chip](../../skills/port-new-chip/SKILL.md) |
| 公共基础 | `common/` | [common/AGENTS.md](../../common/AGENTS.md) | [master-gate](../../skills/master-gate/SKILL.md) |
| 产品清单 | `products/` | [product-ui](../../skills/product-ui/SKILL.md) | [check-interaction-fallback](../../skills/check-interaction-fallback/SKILL.md) |
| 规则本身 | `AGENTS.md`、`skills/`、`docs/framework/architecture/`、`docs/adr/`、`tools/check_3_0_boundaries.py`、`tools/3_0_boundary_exceptions.json` | [AGENTS.md](../../AGENTS.md) | 单独 PR，代码所有者批准 |

## 静态边界门禁与存量例外台账

`tools/check_3_0_boundaries.py` 按 PRD v2.1 第 1.4 节模块依赖矩阵与第 6 节六条铁律（CR-01～CR-06、FR-HAL-03）执行静态门禁：

- **头文件判层与依赖矩阵**。按头文件实际目录和[头文件登记表](../../tools/3_0_header_layers.json)判层，解析相对路径 `#include` 后检查白名单，未列出即禁止。例如 `framework.h` 属公共基础，`resource_lease.h` 属 ③。装配目录只可使用许可的公开契约和基础原语，其他模块不得反向链接装配入口。
- **跨层调用**。`port/http.h`、`port/mqtt.h` 仅限 ④a 使用。② 访问 ④a 时只用 `net/api/include/` 下的云服务公开头，禁止引用 `net.h`、`presence.h`、`discovery.h`、`net/rtc/` 等底层入口。允许 ② 使用 `xiaotai/media.h`，禁止 ④a 使用。② 禁止引用 `xiaotai/api.h`。
- **启动装配**。`firmware/` 无整体豁免。生成板表 `firmware/**/generated/xiaotai_board_gen.c` 须带生成器横幅，只允许引用 `board_ops.h` 和驱动公开头。运行 `python3 tools/generate_3_0_config.py --all --check` 核对内容。启动入口按路径检查，含 `main/main.c` 和 `firmware/linux/app/main.c`，具体许可见检查器的 `boot_entry_headers`。
- **存量例外**。[例外台账](../../tools/3_0_boundary_exceptions.json)按规则、路径、目标头或符号和次数登记，禁止通配。旧工程和旧板适配的目录条目只适用于指定规则。逐项说明理由、迁移议题与删除条件，启动装配许可不记入台账。
- **受信基线**。3.0 PR 从 `origin/3.0` 读取台账，不能用本次修改充当基线。只许删减条目或下调 `count`，禁止新增、增长、等量替换、重引入已退役条目或篡改同键条目的 `issue`、`reason`、`remove_when`。次数减少、存量清除或目录条目无同规则发现时必须同步更新台账。
- **检查范围**。台账由 [CODEOWNERS](../../.github/CODEOWNERS) 与 [保护规则](../../tools/github_guardrails.py)共同保护。以目标分支 CI 为准。静态检查不能代替运行时验证，例如 Lua 权限还须运行主机沙箱测试。模块测试替身的扫描范围和不透明句柄的判断见[边界回归](../../tools/tests/test_p0_boundary_matrix.py)中的跳过说明。

## 协作规则

- 每个议题从最新目标线建一个短分支。3.0 缺陷、必要测试和文档修正投 `3.0`，新功能、新板、新芯片和新驱动投 `3.1`，旧系列紧急修复投 `2.1`。3.x 议题与 PR 各用一个匹配目标线的版本标签。
- 合并前变基到最新目标分支并重跑检查。不直接推送长期分支，不向默认发布线 `main` 提开发 PR。完整约定见[协作规范](../collaboration.md#10-分支pr-与合并)。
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
