# 乐鑫 ESP-Mosaico（ESP32-S31）· 3.0 共享工程

[3.0 AT 速查与 USB 备份](AT.md) · [ESP32 与 BK7258 串口命令](../../development/SERIAL_COMMANDS.md)

[返回开发板目录](../README.md)

[中文](README.md) · [English](README.en.md)

板卡 ID：`espressif-esp-mosaico-v3`（`xiaotai_app`），适用核心板 V1.0 和 V1.2。
启动时先探测 I2C0 接线识别硬件版次再上电。3.0 正式版见
[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)。

## 烧录

| 文件 | 字节数 | SHA-256 |
|---|---:|---|
| [v3.0.0_espressif-esp-mosaico-v3.irisfw](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_espressif-esp-mosaico-v3.irisfw) | 3,757,798 | `09cd26e2b187793aa7769780d9fc23775effee5124b3ae7222964a0223fad5d0` |
| [v3.0.0_espressif-esp-mosaico-v3_app.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_espressif-esp-mosaico-v3_app.bin) | 5,991,952 | `7e1a09e120f22f0d49ce82652047830c706cd164020d2fb79d0675b473cb3817` |

烧录前请对照校验清单 [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt)，不符时停止。

### 安全红线：出厂分区保护（`0x0`–`0x20FFFF`）

> **警示：绝对禁止全片擦除（`erase-flash` / `erase_flash`）或从 `0x0` 写入！**
> `0x0`–`0x20FFFF` 为出厂系统保护区，存放引导程序（`0x2000`）、分区表（`0x8000`）、`otadata`（`0x9000`）、
> `phy_init`（`0xb000`）、`sysmeta`（`0xc000`，Vibe Mode 网络配置）、`vibe_mode` 恢复系统（`0x20000`）、
> `coredump`（`0x1e0000`）与共享 `nvs`（`0x200000`）。破坏该区域会导致板载出厂恢复系统丢失。

小钛应用**仅允许写入 `main_app`（`ota_0` @ `0x210000`）**。写前必须先读回板上分区表，确认 `main_app` 起点为 `0x210000`、
容量足以容纳镜像且不与后续 `assets` 分区重叠。板上实测存在 `0x770000` 的 `main_app` 槽（其后为 `assets` @ `0x980000`），
不能直接照搬工程表中的 `0xdf0000`。

### 正式版安装（应用 BIN 或 IrisFW 二选一）

从 [v3.0.0 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 下载对应文件，
对照同页 `v3.0.0_SHA256SUMS.txt` 核验 SHA-256（Windows 用 `Get-FileHash -Algorithm SHA256`，
Linux 用 `sha256sum`，macOS 用 `shasum -a 256`）。布局、版本或校验值不符时立即停止：

- **只写应用（推荐）**：`v3.0.0_espressif-esp-mosaico-v3_app.bin`（5,991,952 B，SHA-256 `7e1a09e120f22f0d49ce82652047830c706cd164020d2fb79d0675b473cb3817`）。进入 ROM 下载模式后仅写 `0x210000`，保留 `0x0`–`0x20FFFF` 出厂系统与共享 NVS。
- **经 Vibe Mode 更新分区表**：`v3.0.0_espressif-esp-mosaico-v3.irisfw`（3,757,798 B，SHA-256 `09cd26e2b187793aa7769780d9fc23775effee5124b3ae7222964a0223fad5d0`）。仅限兼容的 Vibe Mode 恢复系统（≥ 0.2.0）安装，会同时更新 `0x8000` 分区表扇区；切勿作为原始 BIN 用 esptool 写入。

以下命令行适用于 **esptool 5.x**（若使用 **esptool 4.x**，请将 `read-mac`、`read-flash`、`write-flash` 改为下划线子命令 `read_mac`、`read_flash`、`write_flash`）。
备份文件请保存在仓外私有目录，详见 [USB 备份说明](AT.md#usb)。macOS 请选用 `/dev/cu.*` 并关闭终端自动切换 DTR/RTS。

```sh
# 1. 先按住 BOOT 上电进入 ROM 下载模式，读回分区表并备份共享 NVS
python3 -m esptool --chip esp32s31 -p <串口> --before no-reset --after no-reset --no-stub read-flash 0x8000 0xc00 board_pt.bin
python3 -m esptool --chip esp32s31 -p <串口> --before no-reset --after no-reset --no-stub read-flash 0x200000 0x10000 mosaico-nvs.bin

# 2. 核对分区表容量与文件 SHA-256 后，仅写入 main_app（0x210000）
python3 -m esptool --chip esp32s31 -p <串口> --before no-reset --after watchdog-reset --no-stub write-flash --verify 0x210000 v3.0.0_espressif-esp-mosaico-v3_app.bin
```

重启后打开 115200 8N1 控制台（TinyUSB CDC `XiaoTai Mosaico`），发 `AT+HELP` 与 `AT+VERSION` 核对板卡 ID `espressif-esp-mosaico-v3`
与版本 `3.0.0`（build 1000）。本板只有一个小钛应用槽，无法自动回退；启动失败时重新进入下载模式，刷回已备份的兼容应用。

### 源码构建后只写应用

本地构建后，先读回板上分区表，再用 `app_only_flash.py` 检查并打印写入计划。
核对计划中仅有 `xiaotai_app.bin` 写入 `0x210000`、且 `0x2000`/`0x8000`/`0x9000` 均列为跳过保护后，再执行打印出的命令。

```sh
python3 -m esptool --chip esp32s31 -p <串口> --before no-reset --after no-reset --no-stub read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py output/mosaico/build --project output/mosaico/project \
    --port <串口> --before no-reset --after watchdog-reset --board-partition-table board_pt.bin
```

不要执行全工程烧录或 `write-flash @flash_args`，以免覆盖出厂引导程序、分区表和启动记录。

进入 ROM 下载模式的实板要点（2026-12-16 实测）：先让芯片进入下载模式，再连 ROM 下载口烧写，且必须把 `--before default-reset`
换成 `--before no-reset`。从下载口发 `default-reset` 会重启回出厂系统导致 USB 枚举切换、esptool 连接中断（此步骤不会写数据）。

进下载模式有两种方式：按住 BOOT 再上电；或在出厂系统 / 小钛运行态下，从 USB CDC 串口发出 RTS 抬起 + DTR 拉低、
再在 DTR 为高时放下 RTS 的序列。下载口会以同一 USB 序列号重新出现，但操作系统分配的串口名可能变化。

## 首次使用

1. **联网（原生 Wi-Fi 与只读回退）**：S31 的[默认构建配置](../../../firmware/esp-idf/common/chips/esp32s31/sdkconfig.defaults)关闭了热点配网页与串口配网。设备优先使用 NVS 中已保存的 Wi-Fi；若无保存配置且允许导入，会从 Vibe Mode 的 `sysmeta` 分区（命名空间 `shared` 的 `wifi_ssid` / `wifi_password`）只读获取网络。若无法联网，先回 Vibe Mode 确认已保存的 2.4 GHz Wi-Fi 可用。
2. **扫码或手动绑定**：联网后 480×480 屏幕同时展示绑定二维码与六位数字验证码（保留前导零）。
   - **扫码绑定**：用手机扫描二维码打开 `https://xiaotai.chat/bind/qr/open?code=<6位码>` 按提示确认。
   - **手动绑定**：在浏览器登录[小钛设备页](https://xiaotai.chat/devices)，进入“添加设备”并输入屏幕六位验证码；码过期时使用刷新后的新码。
3. **小钛界面与基础操作**：绑定后进入 480×480 方屏 [LVGL 小钛界面](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)（主题 `lcd480-square`，复用 480×320 横屏的动态表情、状态栏和页面）。首页左滑进入时钟，右滑返回；首次校时前显示 `--:--`，校时后按产品时区显示时间。

串口核对时，先发 `AT+HELP` 确认命令列表，再参照 [AT 速查](AT.md) 发 AT+UI 核对分辨率与主题、发 AT+UI PERF 检查刷新耗时与错误计数。

### Function 主按键（GPIO7）交互映射

板上 **Function 键（GPIO7，低有效、内部上拉、30 ms 去抖）** 映射为主按键 `main`；POWER 键与 BOOT 键不向应用层开放
（BOOT 仅用于上电进 ROM 下载模式）。完整规约见[小钛交互规约](../../../products/companion/INTERACTION_SPEC.md)。

| 状态 | 操作 | 行为 |
|---|---|---|
| 待机 | 单击 | 唤起 AI 对话 |
| 待机 / AI 对话中 | 双击 | 快捷语音呼叫首位有效联系人（微信排前、设备排后；空列表时不呼叫，待机弹微信授权二维码） |
| AI 播报中 | 单击 | 打断当前播报并继续聆听 |
| AI 任意子态 | 长按 0.7 s | 退出 AI 对话回待机 |
| 来电振铃 | 单击 / 双击或长按 0.7 s | 单击接听；双击或长按 0.7 s 拒接 |
| 呼出 / 通话中 | 单击 | 取消呼出或挂断通话 |
| 多人对讲房内 | 按住 / 松开 | 按住开麦发言（PTT），松开停麦回听（待机不绑定入房，房内不绑定双击退房） |
| 待机 | 按满 3 秒且未到 10 秒时松手 | 仅重新配网，保留绑定身份。默认关闭热点门户，请检查已存网络或回到 Vibe Mode 配置 Wi-Fi |
| 待机 | 按满 10 秒 | 立即恢复出厂设置，即使此时松手也会清除凭据和 Wi-Fi 配置 |

## 规格

| 项 | 内容 |
|---|---|
| 芯片 / 框架 | ESP32-S31（320 MHz，RISC-V 双核，512 KiB 共享 HP SRAM/DMA）/ **ESP-IDF v6.1.1** |
| 硬件版次 | 核心板 V1.0 / V1.2（开机自动探测识别；脱敏身份清单见 [`board-identity.json`](../../../boards/espressif/esp-mosaico-v3/board-identity.json)） |
| 存储 | 16 MiB QIO Flash / 16 MiB 八线 PSRAM（200 MHz，启用 `SPIRAM_XIP_FROM_PSRAM`） |
| 屏幕 | 480×480 AMOLED（CO5300，QSPI SPI2 @ 40 MHz，CS GPIO50，D0–D3 GPIO36/51/35/9；SCLK/RST：V1.0 为 44/42，V1.2 为 42/44） |
| 触摸 | CST9217（核心板 V1.0）或 CST9220（核心板 V1.2），I2C `0x5a` @ 400 kHz |
| 音频 | ES8311（I2C `0x19` @ 400 kHz，I2S0 16 kHz 双工：MCLK 54 / BCLK 37 / WS 49 / DIN 40 / DOUT 52；功放 GPIO45，使能延时 120 ms） |
| 按键 / 电源 | Function（GPIO7，`main`）、POWER/BOOT 不给应用；VCC_3V3 软启动 GPIO60（低有效 50 ms PWM），V1.0 编解码器供电 GPIO56 |
| 串口 / USB | USB 2.0 OTG（TinyUSB CDC `XiaoTai Mosaico`，PID `0x4001`）；早期启动日志经 UART0（GPIO58/59） |
| 网络 / 级别 | ESP32-S31 **芯片原生 Wi-Fi**（无 ESP-Hosted 协处理器），`sysmeta` 只读回退 / T2（无摄像头） |

## 音视频参数

| 项 | 参数 |
|---|---|
| 采集 | ES8311，16 kHz 16 位 I2S0 双工（MCLK×256），双声道采集：左声道麦克风（`ADCL`，增益 30 dB）+ 右声道放音电气回采（`DACR`）供 AEC 参考 |
| 放音 | ES8311，16 kHz 16 位双声道 + 功放（GPIO45，开启延时 120 ms）；按 `audio_es8311.c` / `es8311.c`，音量 1–100 映射到 **−46.0 至 +3.5 dB**（0.5 dB 步进，含 +3.5 dB 功放电平补偿），0 为静音（**−95.5 dB**） |
| 回声消除（AEC） | `esp-sr` 2.6.1，16 kHz（512 采样 / 32 ms 帧），按 `port/esp-idf/audio_aec_sr.c` 使用 `AEC_MODE_FD_HIGH_PERF`、`AEC_NLP_LEVEL_AGGR`、滤波器长度 4，麦克风与参考路均前置 100 Hz 二阶巴特沃斯高通滤波（`hpf=1`）；分配在外部八线 PSRAM（`mem=external`） |
| 内存与线程回收（PR #1274） | `3.0` 基线（含 `f5137a34`）已启用 `-Os`、`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=64`、内部预留 128 KiB（`131072`）、`SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY`、`NVS_ALLOCATE_CACHE_IN_SPIRAM`、`MBEDTLS_EXTERNAL_MEM_ALLOC` / `DYNAMIC_BUFFER`，Wi-Fi 静态 RX/TX/BA 池收紧至 `6/6/6` 并关闭 4 项 `ESP_WIFI_*IRAM_OPT`；同时为 `esp32s31-idf6.1`（TiRTC 2.6.3）接入 `thread_join.c` 线程退出回收（`rtc_join`） |
| 摄像头 | 无板载摄像头（外接拼接模块暂不支持） |

## 环境与依赖

使用 **ESP-IDF v6.1.1** 与配套 RISC-V 工具链（`riscv32-esp15.2.0_20251204`）。
共享工程通过 `port/esp-idf/cache_arbiter.c` 将共享 L1 数据缓存仲裁固定为轮询模式，并通过 `port/esp-idf/boot_s31.c` 在外设访问前恢复 BBPLL 时钟。

依赖组件由 [`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32s31/main/idf_component.yml) 与 [`dependencies.lock`](../../../firmware/esp-idf/common/chips/esp32s31/dependencies.lock) 钉版本：

`esp_tinyusb` 2.3.0（`tinyusb` 0.21.0~6）、`esp_lcd_co5300` 2.2.0、`esp_codec_dev` 1.6.2、`mqtt` 1.1.0、`esp-sr` 2.6.1、`esp-dl` `>=3.3.12,<3.3.16`（锁 3.3.15）。

TiRTC 使用官方 `esp32s31-idf6.1`（v2.6.3，`libTiRTC.a` SHA-256 `223ca3a660af2aedb02f882358afb9ecfa866ddd61756ad622c19b5bc2259cb8`），
启用时自动叠加 `sdkconfig.tirtc`（picolibc 与 1000 Hz 节拍）并链接 `thread_join.c`（`--wrap=SA_platInit` / `--wrap=SA_ThreadCloseHandle`）。

## 原理图与硬件资料

硬件事实见 [`boards/espressif/esp-mosaico-v3/board.json`](../../../boards/espressif/esp-mosaico-v3/board.json)，
脱敏身份清单见 [`boards/espressif/esp-mosaico-v3/board-identity.json`](../../../boards/espressif/esp-mosaico-v3/board-identity.json)。

板级接线与供电时序见[板级说明](../../../boards/espressif/esp-mosaico-v3/README.md)与 [`board_hooks.c`](../../../boards/espressif/esp-mosaico-v3/board_hooks.c)；
原理图以乐鑫官方发布的 ESP-Mosaico 资料为准。

## 开发

产品选择在 [`products/companion/product.json`](../../../products/companion/product.json)；启动入口在
[ESP-IDF 共享工程](../../../firmware/esp-idf/app)，依赖锁、分区表与配置默认值在
[S31 芯片配置](../../../firmware/esp-idf/common/chips/esp32s31)。[板表](../../../boards/espressif/esp-mosaico-v3/board.json)与电源钩子随构建自动生成装配。

核心板 V1.0 与 V1.2 共用同一份固件：供电前在 I2C0（GPIO0/1）探测 IMU（`0x69`）与电量计（`0x55`），
任一应答即按 V1.0 复用 I2C0、拉高 GPIO56 编解码器供电并将 QSPI SCLK/RST 切为 GPIO44/42；
两者均无应答时按 V1.2 打开 I2C1（SDA 56 / SCL 3）并保持 SCLK/RST 为 GPIO42/44。

`sdkconfig.defaults` 中的 PSRAM/DMA 分流项（`SPIRAM_MALLOC_ALWAYSINTERNAL=64`、`SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`、
Wi-Fi `6/6/6`、`MBEDTLS_HARDWARE_GCM=n` 等）已由 `tools/tests/test_s31_profile.py` 锁定，请勿随意回退。

## 编译

```sh
. tools/activate_esp_idf.sh
python3 tools/tirtc_sources.py fetch esp32s31-idf6.1
python3 tools/build.py --board espressif-esp-mosaico-v3 --product companion --out output/mosaico \
    --tirtc-dir tirtc-sdk/esp32s31-idf6.1
```

输出目录须为空或尚不存在。固件位于 `output/mosaico/build/xiaotai_app.bin`，生成工程位于 `output/mosaico/project`。
共享工程会自动探测仓库根下的 `tirtc-sdk/esp32s31-idf6.1`。

仅验证本地功能时可跳过 SDK 下载并显式传 `--tirtc-dir ""`（使用空格加空引号，避免 Windows PowerShell 丢弃 `--tirtc-dir=` 的空值）；
此时不包含实时通话、AI 对话与多人对讲能力。

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/build.py --validate
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
python3 -m unittest tools/tests/test_s31_profile.py tools/tests/test_app_only_flash.py
```

## 排查

- **烧录后进不了小钛**：确认仅写入了 `main_app`（`0x210000`）且烧录命令带 `--after watchdog-reset`；切勿使用 `write-flash @flash_args` 或向 `0x0` 写入。
- **电脑上看不到 USB 设备**：共享工程通过 TinyUSB CDC-ACM 提供串口（PID `0x4001`）；早期开机日志可接右侧排针 UART0（GPIO58/59）检查。需重新烧录时按住 BOOT 再上电进 ROM 下载模式。
- **下载口执行 esptool 中途断连**：确认已加 `--before no-reset --no-stub`，避免 `default-reset` 重启回出厂系统切换 USB 设备。
- **`set-target esp32s31` 报不认识目标**：当前环境不是 ESP-IDF v6.1.x，请重新激活 ESP-IDF v6.1.1。
- **屏幕或触摸异常**：确认硬件版次探测正常（V1.0 用 I2C0、V1.2 用 I2C1，触摸地址 `0x5a`），参照 [AT 速查](AT.md) 发 AT+UI 与 AT+UI PERF 查看刷新计数及 `+UI-TOUCH`（`failed_reads`、`stack_free`）。
- **无法联网**：默认构建未开启热点或串口配网，发 `AT+NET` 与 `AT+NET DIAG` 检查连接状态；若未存过 Wi-Fi，请回 Vibe Mode 确认 `sysmeta` 中已保存可用 2.4 GHz 网络。
- **没有声音**：音频走 ES8311（`0x19`）与功放 GPIO45，先发 `AT+STATUS` 与 `AT+MEM` 核对模块初始化与内存余量。

## 验证状态与已知限制

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)（build 1000）已编译，主机或 CI 已验证。重新编译的正式版镜像待实板验证。

### 历史记录

以下按实际版本与构建基线分别记录，未测项均如实标注待实板验证。

#### 已编译与主机验证基线

- **`v3.0.0-rc.6`（build 6）**：ESP-IDF v6.1.1 + 官方 TiRTC 2.6.3 编译通过，主机验包核对 `_app.bin`（6,246,192 B）与 `.irisfw`（3,798,324 B）及写入计划通过。
- **`3.0` 分支 PR #1274（`f5137a34`）后离线构建**：补齐 PSRAM/DMA 分流与 TiRTC 2.6.3 `thread_join.c` 回收后，严格 `--release` 构建 `xiaotai_app.bin` 降至 5,937,328 B（−308,864 B），静态 DIRAM 降至 208,482 B（−51,946 B），ELF 核验 `--wrap` 路由与零 `ts_service.o` 重复 join 通过；相关主机回归测试全过。

#### 既有硬件观测记录（2026-12-16，核心板 V1.2）

- ROM 下载模式识别为 ESP32-S31（revision v0.0，USB-OTG），需 `--before no-reset --no-stub` 连接、`--after watchdog-reset` 复位启动。
- 读回 `0x8000` 分区表证实出厂 `main_app`（`ota_0`）位于 `0x210000`、容量 `0x770000`，其后紧邻 `assets`（spiffs @ `0x980000`，`0x680000`）；使用 `app_only_flash.py --board-partition-table` 可拦截超槽与越界写入。
- esptool 在该 V1.2 单板上曾将封装识别为 NRV32 / 32 MB PSRAM，与当前 16 MB PSRAM 构建配置存在差异，运行期容量与 Flash JEDEC ID、USB VID/PID 尚待专用探针核验。

#### 待实板验证与限制

- 当前 `3.0`（含 PR #1274）固件尚待在实板上完成全量验收：开机与 AI 通话期 DMA 水位、多轮快重入后最大连续块恢复、480×480 CO5300 显示与 CST9217/CST9220 触控、ES8311 放音/AEC 双讲、原生 Wi-Fi 与 `sysmeta` 只读回退及 Function 按键交互。
- 单应用槽布局无双槽自动回退；开发验证包须同时指定 `--board` 与 `--build-dir` 并核验构建收据，不可当成整片镜像写入 `0x0`。
- `boards/espressif/esp-mosaico-v3/board.json` 保持 `status: bring-up`；外接拼接模块（摄像头等）暂不支持。
