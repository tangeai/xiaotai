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
python3 tools/check_3_0_boundaries.py
python3 tools/check_port_contract.py
python3 tools/build.py --validate
bash tools/check.sh
```

### 5. 提交 PR

- 接口变更与实现分开。PR 目标为 `3.0`。
- 完整构建记「已编译」。未上板的功能记「待实板验证」。
- 不提交本机路径、密钥、设备号或无线网络凭证。

无 TiRTC 预编译库的芯片，在能力表中标明依赖实时音视频的业务暂不可用；HTTP 与 MQTT 仍应可用。
