# port/ · L5 系统移植层（RTOS 适配）

> **已被取代（2026-12-19）**：自 2026-12-19 起，xiaotai 架构以 [架构产品需求文档 v2.1](../docs/framework/architecture/prd-framework-architecture.md) 为唯一基准。本页按旧「六层架构」编写，仅供历史参考；与新文档冲突时以新文档为准。完整改写将在 P0 代码拆分时同步完成。

先读：[port/AGENTS.md](AGENTS.md) · [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) · 检查：[layer-l5-port](../skills/layer-l5-port/SKILL.md)。旧 [L5 边界文档](../docs/architecture/05-L5系统移植层边界.md) 仅供历史参考。

| 项 | 内容 |
|---|---|
| 放什么 | 极薄移植壳的公开接口与一致性测试：任务、互斥、信号与事件组、队列、时钟与临界区、按用途申请内存、系统信息；`<平台>/` 放按系统的实现。 |
| 不放什么 | 业务逻辑、板级逻辑、公开接口里的原厂类型、自造原厂已有的系统能力。 |
| 可以依赖 | L6 原厂系统（只在 `<平台>/` 实现里）。不反向依赖公共能力；其他层只能用 `include/` 里的公开头。 |
| 2.x 迁移来源 | `platforms/<平台>/` 中的任务、锁、内存、时钟适配。 |
| 修改权限 | 公开接口受保护；`<平台>/` 实现为适配层。 |

本目录是 3.0 的目标位置。2.x 代码按层用轻 PR 逐步迁入，每次只搬一块、行为不变。

## 现状

| 目录 | 内容 |
|---|---|
| `include/xiaotai/` | 公开头。`port/os.h` 的任务、互斥、信号、队列、事件、临界区都是定长不透明对象，不再漏出任何系统头；`port/atomic.h` 默认透传 `<stdatomic.h>`，工具链缺原子库时用 `XIAOTAI_PORT_ATOMIC_HEADER` 换成替身。 |
| `common/` | 各端口共用的实现：时钟门、日志门、持久存储工作线程、网络规则；`events_fallback.c` 只用临界区和延时拼出事件位，给没有原生事件组的系统先跑起来。 |
| `host/` | POSIX 线程实现，主机测试、Linux 样例和 Windows 样例都用它；每个对象在实现里用 `_Static_assert` 核对尺寸和对齐。 |
| `win32/` | Windows 与 POSIX 的最小差额（`xiaotai_win32_compat.h`），只被强制包含进端口实现，上层看不到。 |
| `tests/` | 不依赖原厂 SDK 的端口测试。 |
| `contract.json` | 移植契约：3.0 全部可移植层要端口、网络驱动和板级包提供的函数，按 OS、KV、Log、Time、Net、Board 分组（由 `tools/check_port_contract.py --write` 生成，CI 逐个核对）。新芯片照它实现，见 [porting-new-chip.md](../docs/framework/porting-new-chip.md)。 |

ESP-IDF 实现随第一块板的样例迁入（要 ESP-IDF 编译才能验证）。

| 怎么验 | 命令 |
|---|---|
| 主机测试（Linux 或 WSL，ASan/UBSan） | `python tools/run_3_0_host_tests.py` |
| Windows 原生样例（zig cc） | `python tools/run_win_sample.py`，手动试玩加 `--play` |
| Linux（POSIX）原生样例 | `python3 tools/run_linux_sample.py`，手动试玩加 `--play` |
| Cortex-M33 裸机符号审计 | `python tools/probe_m33.py --gcc <arm-none-eabi-gcc>` |
| 移植契约（最小 L5 函数清单） | `python3 tools/check_port_contract.py --report` |

ESP-IDF 实现在 `esp-idf/`（os、mem、sys、diag、kv、digest、clock、console、log、scratch、`cache_arbiter.c`）：FreeRTOS 对象铺在 `os.h` 的不透明存储上，编译期核对大小与对齐。MQTT 在 `esp-idf/mqtt.c`：从 2.x 迁入的标准 esp-mqtt 后端（`mqtt_stock.inc` 原样），只在工程锁了 `espressif/mqtt` 时编进来；2.x 的原生覆盖层没有迁，`XIAOTAI_PORT_MQTT_NATIVE_OVERLAY` 打开会直接编译报错。USB 监视暂留 2.x SDK。

HTTP（`esp-idf/http.c`）用平台的 `esp_http_client`，阻塞读写，每步按剩余时限设超时，不用 2.x 那种 1 ms 非阻塞轮询（TLS 握手时会空转）。重定向、头部长度、响应上限这些规则和主机实现共用 `common/http_rules.c`；HTTPS 用证书包校验。同一来源的连接按 `keep_alive` 复用，复用前先窥探一次套接字，对端已关就重连。主机测试 `port_http_idf` 用桩头文件在主机上编译它。


**给本层 Agent**：开工前读上面的边界文档和检查 Skill；只改本目录及其测试；需要别层提供新接口时，按协作框架写跨层接口变更单，不直接改别层。
