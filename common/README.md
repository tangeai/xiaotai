# common/ · 公共能力（贯穿各层）

先读：[边界文档](../docs/architecture/00-六层架构总览与公共能力.md) · 检查：[master-gate](../skills/master-gate/SKILL.md) · [分层协作框架](../docs/framework/分层目录与Agent-Skill协作框架.md)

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

三块只依赖 `port/include/` 的公开头；原子操作经 `xiaotai/port/atomic.h`。`framework_core` 测试要启动身份引擎（L2），放在 `core/identity/tests`。日志、持久存储、串口命令仍是端口服务（`xiaotai/port/log.h`、`kv.h`、`console.h`）；AT 指令依赖硬件抽象层，等 L4 迁入后再搬。

主机测试：`python tools/run_3_0_host_tests.py`；Cortex-M33 裸机符号审计：`python tools/probe_m33.py`。

**给本层 Agent**：开工前读上面的边界文档和检查 Skill；只改本目录及其测试；需要别层提供新接口时，按协作框架写跨层接口变更单，不直接改别层。
