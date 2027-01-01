# port/beken/ · Beken BK7258 ⑦ 统一芯片接口实现

本目录为 Beken BK7258（Armino SMP 架构）提供 3.0 架构第 ⑦ 层统一芯片接口（`port/include/xiaotai/port/`）与 `port/contract.json` 平台实现，并复用 `port/common/` 的公共逻辑（总线校验与虚拟 GPIO、KV worker、时钟门控与 NTP 编解码、控制台行缓冲、HTTP 校验规则、日志门控与持久化、MQTT 配置与停机状态机）。

> **二进制与制品声明**：本端口不收录新增的工具链或 SDK 二进制文件。[仓库规则](../../tools/github_guardrails.py)单独登记的历史预编译库仅限原工程使用。编译固件前请按以下步骤从官方源获取并校验 SDK 与交叉编译工具链。

## 一、固定 SDK 与工具链基线

与 [ADR 0003](../../docs/adr/0003-beken-bk7258-platform.md) 及两块 BK7258 开发板文档保持一致：

| 依赖项 | 固定版本 / 标识 | 官方来源 | 校验值（SHA-256） |
|---|---|---|---|
| Armino SDK | `bk_avdk_smp` 标签（Tag）`release/v3.1.1.10`，锁定提交 `398cab28b938e69ba2071a597daf00845dd080b6`（短号 `398cab28`） | [GitHub 官方仓库](https://github.com/bekencorp/bk_avdk_smp)（[标签（Tag）`release/v3.1.1.10`](https://github.com/bekencorp/bk_avdk_smp/tree/release/v3.1.1.10) / [Gitee 镜像](https://gitee.com/bekencorp/bk_avdk_smp.git)） | 由 `git rev-parse HEAD` 核对精确提交 |
| 交叉工具链 | `gcc-arm-none-eabi-10.3-2021.10`（`arm-none-eabi-gcc 10.3.1 20210824`） | [Arm 官方下载页](https://developer.arm.com/downloads/-/gnu-rm) / [Beken 官方工具链目录](https://dl.bekencorp.com/tools/toolchain/arm/)（`gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2`） | `97dbb4f019ad1650b732faffcc881689cedc14e2b7ee863d390e0a41ef16c9a3` |

## 二、本地环境搭建步骤

建议在 Linux（或 WSL2）主机上执行，默认将工具放置在仓库根目录下被 `.gitignore` 忽略的 `.tools/` 目录中（严禁提交到仓库）：

### 1. 获取并校验 Armino SDK（`bk_avdk_smp`）

下方 `--branch` 指定标签，检出后用 `git rev-parse HEAD` 核对锁定提交。

```bash
mkdir -p .tools
git clone --depth 1 --branch release/v3.1.1.10 \
    https://github.com/bekencorp/bk_avdk_smp.git \
    .tools/bk_avdk_smp-release-v3.1.1.10

# 校验锁定提交（必须输出 398cab28b938e69ba2071a597daf00845dd080b6）
git -C .tools/bk_avdk_smp-release-v3.1.1.10 rev-parse HEAD
```

如 GitHub 访问受限，可将克隆地址替换为官方镜像 `https://gitee.com/bekencorp/bk_avdk_smp.git`，仍须校验相同精确提交 SHA。

### 2. 安装并校验 `gcc-arm-none-eabi-10.3-2021.10`

从 [Arm 官方下载页](https://developer.arm.com/downloads/-/gnu-rm) 或 [Beken 官方工具链目录](https://dl.bekencorp.com/tools/toolchain/arm/) 下载 `gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2` 到 `.tools/downloads/` 后执行：

```bash
# 校验压缩包 SHA-256（须与 97dbb4f019ad1650b732faffcc881689cedc14e2b7ee863d390e0a41ef16c9a3 一致）
sha256sum .tools/downloads/gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2

# 解压并加入 PATH
tar --no-same-owner -xjf .tools/downloads/gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2 -C .tools
export XIAOTAI_TOOLCHAIN_DIR="$PWD/.tools/gcc-arm-none-eabi-10.3-2021.10/bin"
export SDK_DIR="$PWD/.tools/bk_avdk_smp-release-v3.1.1.10"
export PATH="$XIAOTAI_TOOLCHAIN_DIR:$PATH"

# 版本校验（应包含 10.3.1 20210824）
arm-none-eabi-gcc --version | head -n 1
```

### 3. Python 构建依赖与编译前提

Armino AP/CP 构建脚本需要 Python 3 虚拟环境及以下依赖：

```bash
python3 -m venv .tools/bk-python
.tools/bk-python/bin/python -m pip install \
    pycryptodome click future click_option_group cryptography jinja2 PyYAML cbor2 intelhex
```

## 三、模块清单与硬件安全设计

| 能力域 | 源文件 | 说明 |
|---|---|---|
| 能力发现表 | `chip_bk.c` | 注册 `DISCOVERY`、`SYSTEM`、`NETWORK`、`STORAGE`、`HTTP`、`MQTT`、`I2C`、`SPI`、`GPIO`、`PWM`、`PCM`、`DISPLAY`、`CAMERA`、`CODEC` |
| 共享 I2C 控制器锁 | `i2c_lock.h`、`i2c_lock.c` | 对物理控制器（默认 `id=2` / `SIM_I2C1` on GPIO42/43）提供统一互斥锁与引用计数，同步包裹 `XIAOTAI_CHIP_I2C` 事务与 `bk_camera_open()`/`bk_camera_close()` 的 SCCB 阶段，并在相机关闭后为活跃触摸客户端自动恢复总线 |
| 四大外设总线 | `bus_bk.c`、`pins_bk.c`（复用 `port/common/bus.c`） | GPIO（含 `XIAOTAI_GPIO_TASK` 异步分发与注销排空）、I2C、SPI（内部对 GPIO2/3/4 透明封装硬件 SPI/QSPI1 加速，不向 ⑤/⑥ 暴露双控制器交接）、PWM |
| 基础运行时 | `os.c`、`mem.c`、`sys.c`、`diag.c`、`digest.c`、`scratch.c` | Armino SMP FreeRTOS / `rtos_*`、SRAM/PSRAM（`XIAOTAI_MEM_BULK`）、TRNG、mbedTLS SHA-256/HMAC-SHA256、Flash 分区 scratch |
| 存储 / 日志 / 控制台 / 时钟 | `kv_ef.c`、`log.c`、`console.c`、`clock.c` | EasyFlash 命名空间与严格类型隔离 KV、系统日志阈值、`ap_cmd`/CLI 邮箱控制台桥接（`xt` / `xiaotai`）、AON RTC + lwIP UDP 并行 NTP |
| 网络与传输 | `wifi.c`、`http.c`、`mqtt.c` | Armino Wi-Fi STA/AP/扫描封装、lwIP + mbedTLS HTTP/1.1 与 MQTT 3.1.1 客户端 |
| 媒体与加速通道 | `pcm.c`、`codec.c`、`display.c`、`camera.c` | 片上 ADC/DAC 8/16 kHz PCM、Armino AEC、单屏 SPI/QSPI1 与双 QSPI 眼屏显示、DVP H.264（含 `DVP_IOCTL_CMD_H264_IDR_RESET`） |

## 四、主机单元测试与验证状态

`port/beken/tests/` 提供基于最小 mock Armino 头文件的宿主机单元测试（由 `port/CMakeLists.txt` 接入 3.0 主机测试套件，在 ASan + UBSan 下运行）：

```bash
python3 tools/run_3_0_host_tests.py -R port_beken_
```

- **当前验证状态**：
  - **主机或 CI 已验证**：`port/beken/` 能力发现表一致性（`chip_check_cap`）、SPI 外置/原生片选契约（`chip_check_spi`）、GPIO42/43 I2C 与摄像头 SCCB 共享互斥锁并发与错误路径解锁、DVP H.264 关键帧请求、EasyFlash KV 契约、PSRAM/SRAM 内存与系统/日志/scratch 桩测。
  - **已编译**：已接入 [BK7258 共享工程](../../firmware/beken/app/README.md)，支持 AP/CP 联编。两板分别运行 `python3 tools/build.py --board lckfb-bk7258` 和 `python3 tools/build.py --board mgkfb-bk7258`。
  - **待实板验证**：分别核对两板的上电、外设时序和音视频回归，记录板卡、镜像哈希与实测结果。
