# 把小钛 3.0 接到一颗新芯片上

> **已被取代（2026-12-19）**：自 2026-12-19 起，xiaotai 架构以 [架构产品需求文档 v2.1](architecture/prd-framework-architecture.md) 为唯一基准。本文按旧「六层架构」编写，仅供历史参考；与新文档冲突时以新文档为准。完整改写将在 P0 代码拆分时同步完成。

这份指南给要把小钛 3.0 搬到一颗新芯片、一套新 RTOS 上的开发者，照着做就能自助接入。整个过程不用改 `common/`、`core/`、`net/` 的可移植部分，也不用改 `app/`：这些层只经 `port/include/` 的公开头碰系统，新芯片只需补上移植层和板级包。每一步都有工具核对，最后用一个轻 PR 交上来，由 CI 守住。

先读：[六层架构总览](../architecture/00-六层架构总览与公共能力.md) · [L5 系统移植层边界](../architecture/05-L5系统移植层边界.md) · [board 与 product 配置职责](../architecture/07-board与product配置职责说明.md)

## 先看两个现成的参照

| 参照 | 用处 |
|---|---|
| `firmware/linux/xiaotai-linux-sample/`，一条命令 `python3 tools/run_linux_sample.py` | 整个 3.0 业务栈（框架、AI 对话、通话、PCMA 8k 媒体、协议帧、联系人、多人对讲、信令桥、回环 RTC、业务 HTTP API 回环、只读现场诊断）在 POSIX 上跑通，自检 64 步。它用的端口是 `port/host`（POSIX 线程 + 内存存储），是写新端口时最直接的对照。 |
| `port/esp-idf/` | 一个真实 RTOS 端口：任务、锁、队列铺在系统对象上，编译期核对尺寸与对齐。 |

## 五步接入

### 第 1 步：写板清单和产品清单

在自己的工程目录（例如 `firmware/<平台>/<工程>/manifest/`）放两份清单：

- `<板 id>/board.json`：`schema_version` 写 2。
  - `platform` 写 `rtos`。这表示接入期的新芯片板：它不进 `boards/` 登记表，2.x 的构建和发布工具看不到它。
  - `target` 写芯片名，用小写字母、数字和连字符。
  - `capabilities` 和 `peripherals` 要一一对应：声明了 `display` 就要有 `peripherals.display`，以此类推。
  - 字段和取值照 `firmware/linux/xiaotai-linux-sample/manifest/linux-virtual-v3/board.json` 写，把 `platform`、`target` 换掉即可。
- `<产品 id>/product.json`：产品 id 与目录名相同，`board` 写上面的板 id。
  - 选交互配置档（`product/interaction/profiles.json`：`touch-full`、`display-key`、`headless-key`、`eyes-key`）、功能和档位。
  - 功能要的能力，板子必须给得起。

生成器会拦下这些写法：

- 芯片已属某个登记平台（如 `esp32p4` 属于 `esp-idf`）却写 `rtos`；
- `target` 写成 `linux`、`win32` 这类主机平台；
- 不认识的平台名；
- 缺字段，或有不认识的字段；
- `project_dir` 不存在或指到仓库外；
- 能力没有对应的外设；
- 产品要的功能板子给不起。

### 第 2 步：跑契约工具，拿到最小 L5 函数清单

```sh
python3 tools/check_port_contract.py --report       # 分组清单，给人看
python3 tools/check_port_contract.py --json         # 同一份清单，机器可读
```

工具做这几件事：

1. 用 `arm-none-eabi-gcc` 按 Cortex-M33 硬浮点，交叉编译 3.0 全部可移植层：`common/`、`hal/src`、`net/` 的可移植部分、`core/`、`app/`。
2. 收集这些层向外要的每一个符号，按声明它的头文件分组。
3. 与仓库里登记的 [`port/contract.json`](../../port/contract.json) 对照。

| 组 | 在哪声明 | 新芯片要做的 |
|---|---|---|
| OS | `port/os.h`、`mem.h`、`scratch.h`、`atomic.h` | 任务、互斥、信号、队列、临界区、延时与微秒时钟、按用途申请内存 |
| KV | `port/kv.h` | 持久存储（键值，按命名空间） |
| Log | `port/log.h`、`console.h` | 日志级别与输出、串口控制台 |
| Time | `port/clock.h`、`sys.h` | 系统信息、重启、随机数、SHA-256、端口自检 |
| Net | `port/http.h`、`mqtt.h`、`net/src/net_platform.h`、`trace_internal.h` | HTTP、MQTT 客户端，网络驱动（Wi-Fi 或有线、UDP、配网页） |
| Board | `hal/include/xiaotai/board_ops.h` | 板级包选中的板 |

这张表就是新芯片要实现的全部。用不到联网的产品，Net 组可以先给返回 `XIAOTAI_ERR_NOT_SUPPORTED` 的桩。

工具在以下情况失败：外部符号里出现 FreeRTOS、C++ 运行时、原厂 SDK、POSIX 线程符号；出现没在上述头文件里声明、也不在 C 库白名单里的符号；分组结果与 `port/contract.json` 多一个或少一个。

工具链提示：有的 newlib 版本（如 4.4）的 `<inttypes.h>` 缺 `PRId64` 等 64 位格式宏，工具已用 `-D__int64_t_defined=1` 补上。自己的工程遇到同样的问题，照此处理。

### 第 3 步：填 `port/<平台>/` 和 `hal/drivers/`

- `port/<平台>/`：按第 2 步的清单实现。
  - `os.h` 里的对象都是定长不透明存储。把系统对象铺在上面，并用 `_Static_assert` 核对尺寸和对齐（见 `port/host/os.c`）。
  - 各端口共用的实现在 `port/common/`，能直接编进来：时钟门、日志门、持久存储工作线程、HTTP 规则；没有原生事件组的系统，可以先用 `events_fallback.c`。
  - 公开头里不能出现原厂类型。
- `hal/drivers/`：屏、触摸、音频编解码器、按键、摄像头的驱动。板级包按板清单声明的外设，报出它能给的需求位。
- 先让 Linux 样例那段自检在新芯片上跑通：模块用 `call`、`ai_chat`、`desk`，端口换成你的。这一步不需要联网，也不需要外设。

### 第 4 步：本地核对配置和边界

```sh
python3 tools/generate_3_0_config.py --board <board.json> --product <product.json> --out <工程>/generated
python3 tools/generate_3_0_config.py --board <board.json> --product <product.json> --out <工程>/generated --check
python3 tools/check_3_0_boundaries.py
python3 tools/check_port_contract.py
```

- 第一条按清单生成配置头和组件列表：需求位、该编进来的 3.0 组件、板名。生成的文件要提交。
- 第二条核对已提交的生成文件和清单一致：手改过、缺文件、改了清单没重新生成，都会失败。
- 第三条检查分层边界：`core/` 只用原生 C，各层只经公开头依赖。
- 第四条再核对一次移植契约。

### 第 5 步：开一个轻 PR，过全部 CI 门禁

- 一个 PR 只做一件事：例如只加端口，或只加板级包。PR 描述写清芯片、RTOS、跑了哪些检查、结果和没做的部分。
- 不改其他层的公开接口。确实要改时，先按[分层协作框架](分层目录与Agent-Skill协作框架.md)写跨层接口变更单。
- 公开仓脱敏：不提交真实设备号、密钥、MAC、网络名与密码、内网地址、本机路径、人名。

## CI 自维护清单

下表是 CI 每次跑的检查，失败时照右列处理：

| 检查 | 失败说明什么 | 怎么修 |
|---|---|---|
| `tools/generate_3_0_config.py --all --check` | 生成文件与清单不一致 | 重新生成并提交，不要手改生成文件 |
| `tools/tests/test_generate_3_0_config.py` | 生成器对平台、能力、档位的规则变了 | 修生成器，或补反例 |
| `tools/run_3_0_host_tests.py` | 主机测试（ASan/UBSan）失败 | 看失败的测试，修代码 |
| `tools/probe_m33.py` | `common/` 等层在 Cortex-M33 上出现系统符号，或移植函数与白名单不一致 | 按提示修 |
| `tools/check_port_contract.py` | 可移植层多用或少用了移植函数，或碰了原厂、RTOS 符号 | 原厂、RTOS 符号要改走 `port/` 公开头；确实是有意多用或少用，就 `--write` 重写 `port/contract.json`，并在 PR 里说明 |
| `tools/run_linux_sample.py` | POSIX 上的 64 步自检不符 | 看哪一步不符 |
| `tools/run_win_sample.py`（Windows） | 同一段脚本在 Windows 上不符 | 同上 |
| `tools/check_3_0_boundaries.py` | 分层边界被破坏 | 按提示把代码放回该在的层 |

接入期结束、要出正式固件时：在 `tools/firmware/board_registry.py` 登记新平台和它的构建命令，把板清单移进 `boards/`，再走发布流程。这一步会影响 2.x 的构建和发布工具，单独开一个 PR 处理。
