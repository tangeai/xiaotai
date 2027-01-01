# 把小钛 3.0 接到一颗新芯片上

[AGENTS.md](../../AGENTS.md) · [PRD v2.1](architecture/prd-framework-architecture.md) · [port/AGENTS.md](../../port/AGENTS.md) · [port-new-chip](../../skills/port-new-chip/SKILL.md)

本文按 PRD v2.1 七层架构（① ② ③ ④a ④b ⑤ ⑥ ⑦ + 公共基础）说明新芯片接入。
新芯片平台须先有已接受的 [ADR](../adr/README.md)。

接入目标：只实现该芯片具备的 ⑦ 层可选统一芯片接口与总线接口，通过一致性测试；不改 ①②③；不重写可复用的 ⑥ 层控制面驱动。

## 参照

| 参照 | 用处 |
|---|---|
| `firmware/linux/xiaotai-linux-sample/` | 桌面仿真与主机侧业务栈对照 |
| `port/host/` | POSIX 端口对照 |
| `port/esp-idf/` | 真实 RTOS 端口对照 |
| [`port/contract.json`](../../port/contract.json) | 可移植层要求端口提供的函数清单 |

P0 完成统一芯片接口与总线接口初版之前，不启动多芯片各自演化接口。

## 最小文件清单与接入预算

### 同芯片新板

芯片、外设型号和共享工程都已支持时，**总改动不超过 4 个文件，全部位于
`boards/<vendor>/<board>/`**。先只加清单，再按需补齐其余文件。

| 文件 | 何时需要 |
|---|---|
| `board.json` | 必需。声明硬件事实、能力和资源预算，指向已有共享工程。 |
| `board_hooks.c` | 仅在清单无法表达板级初始化时使用。 |
| `README.md` | 需要说明接线、板卡版本或验证方法时使用。 |
| `sdkconfig.defaults` | 该板需要独立的 SDK 默认配置时使用。 |

不得修改 `hal/drivers/CMakeLists.txt`、`firmware/*/app/CMakeLists.txt`、`tools/` 或
`boards/schema/` 来登记板名或路径。缺少可复用的驱动或契约时，先单独补齐相应能力。

按 AC-01 验证声明式接入，确认新板能被发现、通过清单校验并生成配置。

```bash
python3 tools/build.py --list-boards
python3 tools/build.py --validate
python3 tools/generate_3_0_config.py --all --check
```

`--all --check` 比对已提交的生成文件，并在内存中为每块共享工程登记板生成默认产品配置。
检查输出应包含新板 ID。仅加一份清单的完整示例见
[`DeclarativeBoardTests`](../../tools/tests/test_generate_3_0_config.py)。

### 新芯片

**改动已有的非本芯片文件不超过 8 个**。接入前按下列清单核对，已有的公共接口和驱动直接复用。

1. 在 `docs/adr/` 先合入平台 ADR，明确 SDK、工具链和能力范围。
2. 在 `port/<chip>/` 实现端口，按 `port/contract.json` 核对契约，运行
   `port/tests/` 中的端口一致性测试。缺少公开契约时单独提交接口 PR。
3. 在 `firmware/<chip>/app/` 建立最小共享工程，只保留启动入口、生成板表挂载和工程配置。
4. 在 `boards/<vendor>/<board>/board.json` 声明首块板，按 AC-01 验证。

### 从历史提交核对预算

```bash
python3 tools/arch_metrics.py --format json,md
```

默认统计最近 30 天本地可见的非合并提交，可用 `--friction-days 7` 改看最近一周。
JSON 的 `onboarding_friction` 和 Markdown 的「接入摩擦」列出预算、接入数、超预算数和逐项提交。
超预算只在报告中提示，不改变 `--diff` 的结果。浅克隆不统计缺少父提交的边界快照。

- `same_chip_boards` 按新增的 `boards/*/*/board.json` 识别新板，统计该次提交的全部文件。
  即使总数不超过 4，改动板目录外文件也算超预算。
- `new_chips` 按父提交中不存在的 `port/<chip>/` 识别新平台，排除共用目录、公开头、测试和主机模拟端口。
  只计 `port/<chip>/` 和 `firmware/<chip>/` 以外已有文件的修改、删除和改名，改名按原路径计一次。
  同次提交中，清单的 `platform` 与新端口匹配的首板归入新芯片。统计按引入提交计算，不累计后续修改。

## 步骤

### 1. 准备 ADR 与清单

- 提交并合入新芯片平台 ADR。
- 准备 `board.json`：芯片、SDK 版本、存储与外设事实。产品选择放在 `product.json`。
- 列出本芯片能实现的可选接口：系统、网络、存储、OTA、总线、音频 PCM、屏刷新、摄像头、硬编解码、休眠。

### 2. 实现 ⑦ 层接口

```bash
python3 tools/check_port_contract.py --report
python3 tools/check_port_contract.py --json
```

- 在 `port/<平台>/` 实现清单中的函数。公开头不含原厂类型。
- 提供 ⑥ 层所需的统一总线 API。
- 集成型芯片若跳过 ⑥，由 ⑤ 直连原厂封装，对上仍给出一致接口与能力表。
- `firmware/` 已取消整体豁免，只按路径模式许可带生成器横幅的 `generated/xiaotai_board_gen.c`（仅引 `board_ops.h` 与 `hal/drivers` 公开头）和最小 `main.c` 启动入口（仅引 SDK、⑦ 公开非网络头及过渡期入口头）。

### 3. 复用 ⑥ 层驱动并登记板级事实

- 已有型号的控制面驱动直接复用，不按芯片复制。
- 新器件按 [new-peripheral-driver](../../skills/new-peripheral-driver/SKILL.md) 新增驱动。
- 按[开发板能力声明与显示/交互对接指南](board-capability-and-display-guide.md)核对屏幕、触摸和按键，再选择产品配置。
- `board.json` 只写硬件事实。

### 4. 本地核对

```bash
python3 tools/generate_3_0_config.py --board <board.json> --product <product.json> --out <工程>/generated
python3 tools/generate_3_0_config.py --board <board.json> --product <product.json> --out <工程>/generated --check
```

从板卡列表中找到目标板的 ID，用它替换 `<id>`，再核对构建预览中的板卡、变体、工程目录和构建命令。

```bash
python3 tools/build.py --list-boards
python3 tools/build.py --board <id> --dry-run
python3 tools/check_3_0_boundaries.py
python3 tools/check_port_contract.py
python3 tools/build.py --validate
bash tools/check.sh
```

代码生成通过不能证明实板可用。`--dry-run` 只预览构建命令，不执行编译。请在目标板上验证功能并记录结果。

### 5. 提交 PR

- 接口变更与实现分开。新芯片和新开发板的 PR 统一提交到 `3.1` 分支。
- 完整构建记「已编译」。未上板的功能记「待实板验证」。
- 不提交本机路径、密钥、设备号或无线网络凭证。

无 TiRTC 预编译库的芯片，在能力表中标明依赖实时音视频的业务暂不可用；HTTP 与 MQTT 仍应可用。
