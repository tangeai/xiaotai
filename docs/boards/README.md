# 已支持开发板

[中文](README.md) · [English](README.en.md)

先看板上丝印、屏幕和 PCB（印刷电路板）版次，再点型号打开操作指南。「—」表示没有 2.x 归档。

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 正式版（Latest）覆盖十款板。按 3.0 板卡 ID [下载对应文件并核对 SHA-256](../downloads.md#sha-256)，不符时停止。

立创实战派 S3 是同一块板的两个工程。2.x 用 [`lckfb-esp32s3`](lckfb-esp32s3/README.md)，3.0 用 [`lckfb-szpi-esp32s3`](lckfb-szpi-esp32s3/README.md)。下表所列 10 款板对应 11 份清单。

| 型号与指南 | 硬件识别 | 2.x 归档 | 3.0 板卡 ID | v3.0.0 安装方式 |
|---|---|---|---|---|
| [立创实战派 S3](lckfb-szpi-esp32s3/README.md) | PCB V1.0.1 · ST7789 · 16 MB Flash / 8 MB PSRAM | [2.x](../downloads.md#lckfb-esp32s3) | `lckfb-szpi-esp32s3` | esptool `_merged.bin` @ `0x0` |
| [M5Stack CoreS3-Lite](m5stack-cores3-lite/README.md) | K128-Lite · ILI9342C · 16 MB Flash / 8 MB PSRAM | [2.x](../downloads.md#m5stack-cores3-lite) | `m5stack-cores3-lite` | esptool `_merged.bin` @ `0x0` |
| [Waveshare P4 3.5″](waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md) | rev3 · ST7796 · 16 MB Flash / 32 MB PSRAM | — | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | esptool `_merged.bin` @ `0x0` |
| [Waveshare P4 4.3C](waveshare-esp32p4-touch-lcd-43c-v10/README.md) | PCB V1.0 · ST7701 · 32 MB Flash / 32 MB PSRAM | [2.x](../downloads.md#waveshare-esp32p4-touch-lcd-43c-v10) | `waveshare-esp32p4-touch-lcd-43c-v10` | esptool `_merged.bin` @ `0x0` |
| [Waveshare C6 1.8″](waveshare-esp32-c6-touch-amoled-1-8-v2/README.md) | V2 · CST820 · 16 MB Flash / 无 PSRAM | — | `waveshare-esp32-c6-touch-amoled-1-8-v2` | esptool `_merged.bin` @ `0x0` |
| [Xmini C3 V3](xmini-c3-v3/README.md) | SSD1306 · 16 MB Flash / 无 PSRAM | — | `xmini-c3-v3` | esptool `_merged.bin` @ `0x0` |
| [Espressif Mosaico S31](espressif-esp-mosaico-v3/README.md) | V1.0 / V1.2 · 480×480 | — | `espressif-esp-mosaico-v3` | `_app.bin` @ `0x210000` / `.irisfw` |
| [立创实战派 BK7258](lckfb-bk7258/README.md) | FT6336 · 8 MiB Flash / 16 MiB PSRAM | [2.x](../downloads.md#lckfb-bk7258) | `lckfb-bk7258` | BKFIL `_all-app.bin` @ `0x0` |
| [觅感 BK7258](mgkfb-bk7258/README.md) | 2 × GC9D01 · 8 MiB Flash / 16 MiB PSRAM | [2.x](../downloads.md#mgkfb-bk7258) | `mgkfb-bk7258` | BKFIL `_all-app.bin` @ `0x0` |
| [Luckfox Pico Ultra W](luckfox-pico-ultra-w/README.md) | RV1106 · eMMC · MIS5001 | — | `luckfox-pico-ultra-w` | Windows 首装 `_usb.zip` |

**先备份。** 六种 ESP 整片包都会覆盖 NVS（非易失存储），需要重新配网和绑定。开发者要保留配置时，按本板指南读回分区表，核对应用槽。Flash 是闪存，PSRAM 是外部运行内存。表中容量来自板卡清单。

- Mosaico 禁止整片擦除或从 `0x0` 写入。仅写应用选 BIN。未签名的 IrisFW 仅限兼容的 Vibe Mode 恢复系统 ≥ 0.2.0，还会更新分区表扇区。
- 两款 BK7258 须保留射频校准和工厂数据，不能互刷。
- 幸狐需先装原厂 Buildroot 250607。已有小钛请用完整更新 `.tar`，详见[安装指南](../../boards/luckfox/pico-ultra-w/flash.md)。

### SHA-256

[v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt)

SHA-256 `25ab141516478ea08f99cf1256549fa953eead94687289e4a6108c45dd8bef13`

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 十板已编译，主机或 CI 已验证。正式版重新编译后未重跑实板，待实板验证。发布说明中的实板结果仅覆盖 rc.8 的立创 S3 与微雪 P4 4.3C 指定场景。

### 历史记录

**验证范围**　rc.4（`31507dd2`，build 4）十板已编译，主机验包记录见发布页，均待实板验证。C6 主控板与 Xmini C3 跳过语音测试。前置提交 `49eda131` 的 CoreS3-Lite 和 P4 3.5 英寸专项结果仅适用于当时固件。

## 未发布的开发板

以下两款均不在 v3.0.0 正式版安装包中，待实板验证。

| 型号与指南 | 板卡 ID | 硬件与适配范围 |
|---|---|---|
| [立创实战派 ESP32-S31 先锋版](lckfb-szpi-esp32s31/README.md) | `lckfb-szpi-esp32s31` | V1.3 · 320×240 触摸屏 · 按键 · ES8389 · Wi-Fi · 16 MB Flash / 16 MB PSRAM。无摄像头和硬件 AEC。3.1 单槽工程已编译，不能用 S3 固件或双槽 OTA。 |
| [百里 ACE86S Module + Baseboard V3](ace86s-baseboard-v3/README.md) | `ace86s-baseboard-v3` | BR28 · 单麦 · DAC 内部回声参考 · PB1 单键 · BK7238 模组。无屏、无摄像头，存储容量待核实，仅提供诊断工程。 |

## 板卡 ID 更名对照

目录名和板卡 ID 按厂商官方型号书写。同一型号的硬件版次引脚不兼容时，名字里保留版次；其余版次只记在 `board.json` 的 `revision`。查旧文档、旧日志或旧编译目录时按下表换算。

| 官方型号 | 旧 ID | 新 ID | 旧目录 | 新目录 |
|---|---|---|---|---|
| ESP32-P4-WIFI6-Touch-LCD-3.5 | `waveshare-p4-rev3-v3` | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | `boards/waveshare/p4-rev3-v3` | `boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5` |
| 立创·实战派 ESP32-S3 | `lckfb-szpi-esp32s3-v3` | `lckfb-szpi-esp32s3` | `boards/lckfb/szpi-esp32s3-v3` | `boards/lckfb/szpi-esp32s3` |
| Xmini-C3 V3 | `xmini-c3-v3-v3` | `xmini-c3-v3` | `boards/xmini/c3-v3-v3` | `boards/xmini/c3-v3` |

适配新板时参阅[板卡能力与交互指南](../framework/board-capability-and-display-guide.md)和[文档要求](../../CONTRIBUTING.md#文档要求)。同步更新清单、板级说明和操作指南。照片须与实物版次、屏幕尺寸相符，不能用相近型号代替。
