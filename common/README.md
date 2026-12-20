# common/ · 公共能力（贯穿各层）

> **已被取代（2026-12-19）**：自 2026-12-19 起，xiaotai 架构以 [架构产品需求文档 v2.1](../docs/framework/architecture/prd-framework-architecture.md) 为唯一基准。本页按旧「六层架构」编写，仅供历史参考；与新文档冲突时以新文档为准。完整改写将在 P0 代码拆分时同步完成。

先读：[common/AGENTS.md](AGENTS.md) · [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) · 检查：[master-gate](../skills/master-gate/SKILL.md)。旧 [六层总览](../docs/architecture/00-六层架构总览与公共能力.md) 仅供历史参考。

| 项 | 内容 |
|---|---|
| 放什么 | 事件调度框架、日志、AT 指令、持久存储、JSON 等不带业务语义的公共接口与实现。构建校验工具在 `tools/`。 |
| 不放什么 | 依赖 L1、L2；在实时路径上打日志；通话中直接写闪存。 |
| 可以依赖 | L5 移植壳的公开头（`port/include/`）；网络两件（`http`、`mqtt`）除外。 |
| 2.x 迁移来源 | `platforms/<平台>/` 中的串口命令、日志、存储。 |
| 修改权限 | 受保护：代码所有者必审。 |

本目录是 3.0 的目标位置。2.x 代码按层用轻 PR 逐步迁入，每次只搬一块、行为不变。

## 现状

| 目录 | 内容 |
|---|---|
| `framework/` | 事件调度框架：业务主任务、意图、活动与资源让位、定时器、设置存储。 |
| `json/` | JSON 解析、查询与写出。 |
| `eventlog/` | 事件日志：事件、主题、读取与引擎。 |
| `at/` | AT 指令。其中只读现场诊断控制台 `xiaotai/at_diag.h`（`src/at_diag.c`）自成一体、不带完整引擎：`AT`、`AT+HELP`、`AT+VERSION`（版本、构建号、板、硬件版本、芯片、ELF 摘要前 16 位）、`AT+STATUS`、`AT+MEM`（内部 RAM、PSRAM、分配失败次数、各开机阶段的最低内部 RAM）、`AT+HAL`，后两类数据源由上层给；不认识的命令、带参数、坏字符、超长行都安全报错，含 IPv4 地址或 ssid/password/psk/key= 的输出行一律扣下。主机测试 `at_diag`。 |

三块只依赖 `port/include/` 的公开头；原子操作经 `xiaotai/port/atomic.h`。`framework_core` 测试要启动身份引擎（L2），放在 `core/identity/tests`。日志、持久存储、串口命令仍是端口服务（`xiaotai/port/log.h`、`kv.h`、`console.h`）；AT 指令的完整引擎依赖硬件抽象层，等 L4 迁入后再接入产品；只读诊断控制台只用移植层的 `xiaotai/port/sys.h`、`mem.h`。

主机测试：`python tools/run_3_0_host_tests.py`；Cortex-M33 裸机符号审计：`python tools/probe_m33.py`。

**给本层 Agent**：开工前读上面的边界文档和检查 Skill；只改本目录及其测试；需要别层提供新接口时，按协作框架写跨层接口变更单，不直接改别层。
