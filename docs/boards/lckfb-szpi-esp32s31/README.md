# 立创实战派 ESP32-S31 先锋版 V1.3

[返回开发板目录](../README.md)

板卡 ID：`lckfb-szpi-esp32s31`。**仅代码适配与编译验证，尚未实物真机验证，也还没有发布固件。**硬件依据为[#1157 的 V1.3 原理图核对记录](https://github.com/tangeai/xiaotai/issues/1157)，不适用于同名 ESP32-S3 板。

## 烧录

板级默认配置使用 CH343P 串行控制台（UART0，115200 8N1），关闭原生 USB CDC。先按[编译](#编译)生成输出目录，再执行烧录与串口查看：

```sh
idf.py -C out-szpi-s31/project -B out-szpi-s31/build -p <串口> flash monitor
```

16 MiB Flash 仅有一个 `factory` 应用分区，起点 `0x10000`，容量 15 MiB（`0xf00000`），不能按双槽 OTA 流程升级或回滚。烧录命令与下载模式切换按芯片与板级配置整理，尚未在实物真机上实测。

## 首次使用

按当前代码与 `companion` 产品配置，开机后以 320×240 横屏显示 LVGL 伴侣触摸界面，并启用热点网页配网与串口配网。GPIO61 兼作主按键（低有效上拉）。

以上按代码与配置描述，实际冷启动、显示、触摸与配网流程待首次实板验证后核对。

## 规格

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-S31（RISC-V 320 MHz），16 MiB QIO Flash，16 MiB Octal PSRAM（200 MHz） |
| 屏幕 | 320×240 16 位横屏，ST7789（SPI2，80 MHz，GPIO39 低有效背光 5 kHz） |
| 触摸 | FT5x06 / FT6336（共享 I2C0 `0x38`，复位 GPIO55） |
| 音频 | ES8389（共享 I2C0 `0x10`，I2S0 256×MCLK），NS4150B 功放（使能 GPIO49 + ALDO4 电源门控） |
| 电源管理 | TG28-ESP（LP I2C `0x34`，SDA=GPIO7，SCL=GPIO6）：BLDO2（屏/触摸 3.3 V）先于 BLDO1（音频 3.3 V）上电，ALDO4（功放 3.3 V）按需启停 |
| 按键 | GPIO61 单键（低有效上拉，30 ms 去抖） |
| 控制台与网络 | CH343P UART0（115200 8N1，关闭原生 USB CDC）；Wi-Fi（热点网页与串口配网） |
| 未接入 | 摄像头、惯性传感器、存储卡、外部时钟芯片、硬件回声参考（不改动摄像头 2.8 V ALDO2） |
| 级别 | T2（状态 `bring-up`） |

## 音视频参数

| 项 | 参数 |
|---|---|
| 采集 | ES8389，16 kHz 16 位双声道（I2S0，64fs 位时钟，固定 24 dB 麦克风增益，无硬件回声参考） |
| 放音 | ES8389，16 kHz 16 位双声道，NS4150B 功放使能（GPIO49）与 ALDO4 电源门控 |
| 视频 | 无（未接入摄像头） |

## 环境与依赖

使用 ESP-IDF v6.1.1 及对应的 RISC-V 工具链。单槽板级精简组件依赖钉在[`boards/lckfb/szpi-esp32s31/idf_component.yml`](../../../boards/lckfb/szpi-esp32s31/idf_component.yml)（`espressif/esp_codec_dev` 1.6.2、`espressif/mqtt` 1.1.0），不继承 CDC、CO5300 或 AEC 栈。

TiRTC 使用官方 `esp32s31-idf6.1` 组件（见[`net/rtc/sources.json`](../../../net/rtc/sources.json)），仅本地拉取并校验哈希，不入仓库。

## 原理图与硬件资料

- 原理图核对记录：[#1157 的 V1.3 原理图核对记录](https://github.com/tangeai/xiaotai/issues/1157)
- 板级清单：[`boards/lckfb/szpi-esp32s31/board.json`](../../../boards/lckfb/szpi-esp32s31/board.json)
- 电源与功放钩子：[`boards/lckfb/szpi-esp32s31/board_hooks.c`](../../../boards/lckfb/szpi-esp32s31/board_hooks.c)
- 单槽默认配置：[`boards/lckfb/szpi-esp32s31/sdkconfig.single-slot.defaults`](../../../boards/lckfb/szpi-esp32s31/sdkconfig.single-slot.defaults)

## 开发

板级引脚与外设声明在[`boards/lckfb/szpi-esp32s31/board.json`](../../../boards/lckfb/szpi-esp32s31/board.json)，TG28-ESP 电源轨上电顺序与功放门控在[`boards/lckfb/szpi-esp32s31/board_hooks.c`](../../../boards/lckfb/szpi-esp32s31/board_hooks.c)。

产品选择在[`products/companion/product.json`](../../../products/companion/product.json)，共用[ESP-IDF 共享工程](../../../firmware/esp-idf/app)与[LVGL 伴侣入口](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)。

## 编译

激活 ESP-IDF v6.1.1 后，在仓库根目录执行：

```sh
python3 tools/tirtc_sources.py fetch esp32s31-idf6.1
python3 tools/build_3_0.py --board boards/lckfb/szpi-esp32s31/board.json \
  --product products/companion/product.json --s31-single-slot --out out-szpi-s31
```

输出目录须为空或尚不存在；生成的应用镜像位于 `out-szpi-s31/build/xiaotai_app.bin`。

## 测试

```sh
python3 tools/build.py --validate
python3 tools/generate_3_0_config.py --all --check
python3 -m unittest tools.tests.test_generate_3_0_config -k szpi_s31
```

其中 `test_szpi_s31_power_sequence` 会以严格 C11（`-std=c11 -Wall -Wextra -Werror`）编译并运行[`boards/lckfb/szpi-esp32s31/tests/power.c`](../../../boards/lckfb/szpi-esp32s31/tests/power.c)，覆盖上电顺序、幂等性、功放轨启停、I2C 超时回滚与已有异常电压轨拒绝热切换。

## 排查

- 构建提示不认识 `esp32s31` 目标：确认已激活 ESP-IDF v6.1.1 环境。
- 构建脚本拒绝执行：确认 `--out` 指向空目录或尚不存在的目录。
- 电源轨初始化失败或屏/音频无响应（待实板核对）：通过 CH343P UART0（115200 8N1）检查 LP I2C 与 TG28-ESP（`0x34`）日志；已开启的电源轨若电压不是 3.3 V，初始化会主动报错，不热切换。
- 无法双槽 OTA 升级或回滚：本板采用 15 MiB 单槽 `factory` 布局，不支持双槽 OTA 切换。

## 验证状态与已知限制

- 状态：主机测试与配置检查已通过，ESP-IDF v6.1.1 单槽固件（含官方 TiRTC 2.6.3）已编译，**尚未获取实物真机，待实板验证**。
- 板卡清单 `status` 为 `bring-up`，不进入下载页和发布资产；单槽分区不支持双槽 OTA 升级或回滚。
- 未接入摄像头、惯性传感器、存储卡及外部时钟芯片，不声明硬件回声参考；摄像头电源 ALDO2 为 2.8 V，本次不改动。
- TODO（待实板验证）：
  1. 核对冷启动、绑带采样、16 MiB Octal PSRAM、BOOT 按键与重复复位。
  2. 测量 TG28-ESP 的 BLDO2（屏和触摸）先于 BLDO1（音频）上电，两路均为 3.3 V。已开启的电源轨若电压不符，初始化应失败，不热切换。
  3. 检查 ST7789 横屏 320×240 四色、低有效背光与 FT6336 四角坐标。
  4. 检查 ES8389 的 16 kHz、64fs 位时钟、双麦通道与固定 24 dB 增益，测量 NS4150B 使能脚与 ALDO4 的启停时序，试听录放音和爆音。
  5. 验证无线配网、云端绑定、掉电恢复和真人双向 AI 对话。
