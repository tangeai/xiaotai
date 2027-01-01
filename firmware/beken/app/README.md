# firmware/beken/app/ · Beken BK7258 3.0 共享原厂工程

本目录是 Beken BK7258（Armino SMP 双核 AP + CP 架构）的 3.0 共享原厂工程，严格遵循 [ADR 0003](../../../docs/adr/0003-beken-bk7258-platform.md) 与 [芯片平台环境说明](../../../docs/collaboration.md#芯片平台环境说明)。

> **新工程准入**：本目录不接收工具链、SDK 压缩包或构建生成的 `.bin`、`.elf`、`.a`。请从官方源获取并校验依赖，放在 Git 忽略的目录或仓库外缓存中。[仓库检查规则](../../../tools/github_guardrails.py)单独登记了历史工程的预编译静态库，这些存量条目不授权新增库。

## 构建已注册板卡

完成下方环境配置后，在仓库根目录按实物选择一条命令。

```bash
python3 tools/build.py --board lckfb-bk7258
python3 tools/build.py --board mgkfb-bk7258
```

## 一、锁定 SDK 与工具链基线

| 依赖项 | 锁定版本 / 提交 | 官方来源 | 校验值（SHA-256） |
|---|---|---|---|
| Armino SDK | `bk_avdk_smp` 标签（Tag）`release/v3.1.1.10`，锁定提交 `398cab28b938e69ba2071a597daf00845dd080b6`（短号 `398cab28`） | [GitHub 官方仓库](https://github.com/bekencorp/bk_avdk_smp)（[标签（Tag）`release/v3.1.1.10`](https://github.com/bekencorp/bk_avdk_smp/tree/release/v3.1.1.10) / [Gitee 官方镜像](https://gitee.com/bekencorp/bk_avdk_smp.git)） | 锁定提交 `398cab28b938e69ba2071a597daf00845dd080b6`；`git archive --format=tar HEAD` 归档 SHA-256：`0748cd735d167434d84dcd9da27a578d8348e5e760befb762b7f1fb24dcdd8e6` |
| ARM 交叉工具链 | `gcc-arm-none-eabi-10.3-2021.10`（`arm-none-eabi-gcc 10.3.1 20210824`） | [Arm 官方下载页](https://developer.arm.com/downloads/-/gnu-rm) / [Beken 官方工具链目录](https://dl.bekencorp.com/tools/toolchain/arm/)（`gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2`） | `97dbb4f019ad1650b732faffcc881689cedc14e2b7ee863d390e0a41ef16c9a3` |

## 二、干净环境搭建与校验步骤

以下默认使用仓库根下被 `.gitignore` 忽略的 `.tools/` 目录（也可改用任意仓库外缓存路径并通过 `SDK_DIR`、`XIAOTAI_TOOLCHAIN_DIR`、`XIAOTAI_PYTHON_BIN` 传入）：

### 1. 检出并校验 Armino SDK（`bk_avdk_smp`）

下方 `--branch` 指定标签，检出后用 `git rev-parse HEAD` 核对锁定提交。

```bash
mkdir -p .tools
git clone --depth 1 --branch release/v3.1.1.10 \
    https://github.com/bekencorp/bk_avdk_smp.git \
    .tools/bk_avdk_smp-release-v3.1.1.10

# 1) 校验锁定提交（必须输出 398cab28b938e69ba2071a597daf00845dd080b6）
git -C .tools/bk_avdk_smp-release-v3.1.1.10 rev-parse HEAD

# 2) 校验确定性归档 SHA-256（须与 0748cd735d167434d84dcd9da27a578d8348e5e760befb762b7f1fb24dcdd8e6 一致）
git -C .tools/bk_avdk_smp-release-v3.1.1.10 archive --format=tar HEAD | sha256sum
```

如 GitHub 访问受限，可将克隆地址替换为官方镜像 `https://gitee.com/bekencorp/bk_avdk_smp.git`，仍须校验相同精确提交哈希与归档 SHA-256。

### 2. 下载、校验并配置 `gcc-arm-none-eabi-10.3-2021.10`

从 [Arm 官方下载页](https://developer.arm.com/downloads/-/gnu-rm) 或 [Beken 官方工具链目录](https://dl.bekencorp.com/tools/toolchain/arm/) 获取 `gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2` 至 `.tools/downloads/`：

```bash
# 校验 SHA-256（须与 97dbb4f019ad1650b732faffcc881689cedc14e2b7ee863d390e0a41ef16c9a3 一致）
echo "97dbb4f019ad1650b732faffcc881689cedc14e2b7ee863d390e0a41ef16c9a3  .tools/downloads/gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2" | sha256sum -c -

tar --no-same-owner -xjf .tools/downloads/gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2 -C .tools
export SDK_DIR="$PWD/.tools/bk_avdk_smp-release-v3.1.1.10"
export XIAOTAI_TOOLCHAIN_DIR="$PWD/.tools/gcc-arm-none-eabi-10.3-2021.10/bin"
export PATH="$XIAOTAI_TOOLCHAIN_DIR:$PATH"

# 版本核对（应含 10.3.1 20210824）
arm-none-eabi-gcc --version | head -n 1
```

### 3. 准备 Python 构建依赖

```bash
python3 -m venv .tools/bk-python
.tools/bk-python/bin/python -m pip install \
    setuptools pycryptodome click future click_option_group cryptography jinja2 PyYAML cbor2 intelhex
export XIAOTAI_PYTHON_BIN="$PWD/.tools/bk-python/bin"
```

## 三、双核构建方式（v2 共享工程协议）

以下原生脚本和样例夹具用于开发、验证构建契约。夹具不属于已注册板卡。

本工程通过 `tools/build.sh` 对接 `tools/build.py` 与 `tools/generate_3_0_config.py` 的 v2 共享工程协议：

```bash
bash firmware/beken/app/tools/build.sh \
    --board <板清单路径> \
    --product <产品清单路径> \
    --variant default \
    --out <输出目录> \
    --generated-dir <生成配置目录>
```

`tools/build.sh` 会自动校验 `--variant` 是否在所选 `--board` 清单声明范围内；若复用同一 `--out` 或 `--generated-dir` 目录切换不同开发板/产品/配置，脚本会通过配置签名自动清理旧生成物与 `.build` 缓存，防止串板残留。

示例（以当前 v2 夹具清单为例，两板统一使用 `products/companion/product.json`，产物与中间目录放在仓库外临时目录中）：

```bash
# 1) 单屏 + 独立触摸（lckfb-bk7258）
bash firmware/beken/app/tools/build.sh \
    --board boards/schema/fixtures/lckfb-bk7258-v3.json \
    --product products/companion/product.json \
    --variant default \
    --out /tmp/bk7258-out/lckfb \
    --generated-dir /tmp/bk7258-gen/lckfb

# 2) 双眼屏 + 多按键无触摸（mgkfb-bk7258）
bash firmware/beken/app/tools/build.sh \
    --board boards/schema/fixtures/mgkfb-bk7258-v3.json \
    --product products/companion/product.json \
    --variant default \
    --out /tmp/bk7258-out/mgkfb \
    --generated-dir /tmp/bk7258-gen/mgkfb
```

## 四、工程分层与配置约定

- **启动入口**（`main/main.c`）：仅执行 `bk_init()`、`media_service_init()` 并调用芯片中立入口 `xiaotai_app_start()`（`xiaotai/app_start.h`），不编写产品 UI、业务状态机或媒体流控，不引用遗留 `platforms/beken/` 头文件。
- **按板配置与共享 CP 基线**：`tools/render_kconfig.py` 依据 `--board` JSON 中的 `sdk_managed` 自动生成临时 AP/CP Kconfig 覆写（退出时自动清理，不污染仓库），始终在 CP 配置中开启 `CONFIG_BSSID_CONNECT=y` 以对齐 `net/beken/wifi_driver.c` 入网安全策略，并对单线 SPI/QSPI 显示板设置 `CONFIG_QSPI_LINE_MODE=1` 以免误占 LCD DC（GPIO5）与按键（GPIO7）引脚。
- **L5/L6 复用**：单屏 ST7789 与 FT6336 触摸在 `hal/beken/` 直接复用 `hal/drivers/st7789` 与 `hal/drivers/ft6336`；双眼 GC9D01 经 `hal/beken/dual_eye_split.c` 对外暴露单一逻辑画布；TiRTC 通过 `net/rtc/tirtc/CMakeLists.txt` 的 `ARMINO_SOC=bk7258` 与 `-mfpu=fpv5-sp-d16` 硬浮点 ABI 守卫链接。
