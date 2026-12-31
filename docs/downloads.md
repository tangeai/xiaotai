# 固件下载与发布通道

[中文](downloads.md) · [English](downloads.en.md)

本页提供 **正式稳定版（`v2.1` 稳定线，5 块已实板验证板卡）** 与 **3.0 预发布候选（全 10 块板卡）** 两个并行通道。下载前请核对实物型号、PCB（印刷电路板）版本和[统一发行规则](development/release-policy.md)。

| 通道 | 适用人群 | 覆盖范围 | 验证状态与入口 |
|---|---|---|---|
| **正式稳定版** | 日常使用、开箱即刷 | 5 块已发布开发板（`v2.1.3` / `v2.1.6`） | **已实板验证**（详见各版发布说明）→ [下方各板下载条目](#正式稳定版v21-稳定线) |
| **3.0 预发布候选** | 抢先体验 3.0 架构、测试与二次开发 | 全 10 块开发板（ESP32 全系 + BK7258 + RV1106） | **待实板验证**（已完成隔离编译与主机验包）→ [3.0 预发布候选（全 10 板）](#30-预发布候选全-10-板) |

## 烧录前安全须知

- **ESP32-S3 / P4 / C6 / C3 整片（`_merged.bin`）**：从 `0x0` 写入，会覆盖 NVS（非易失性存储）中的 Wi-Fi、绑定信息与服务发现地址；刷后需重新配网和绑定。微雪 P4 4.3 寸首次开机更新板载 C6 协处理器期间**切勿断电或拔线**。
- **ESP32-S31（乐鑫 ESP-Mosaico）**：**严禁从 `0x0` 整片烧录或全片擦除**。必须保留前 2 MiB 出厂系统与 `0x200000` 共享 NVS，仅写入应用槽 `0x210000`（`_app.bin`）或通过 Vibe Mode ≥0.2.0 安装 `.irisfw`。
- **BK7258（`_all-app.bin`）**：使用 BKFIL 或[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)从 `0x0` 写入。首刷前请先备份原厂 RF（射频）校准数据，**严禁全片擦除**。
- **RV1106 Linux（幸狐 Pico Ultra W）**：`_usb.zip` 仅供符合前提的设备通过 Windows ADB 首装（先运行 `install.cmd check`）；已有小钛设备升级必须使用同版本完整 `.tar`，不要拿首装 ZIP 覆盖。
- **跨系列升级提示**：3.0 不开放从 2.x 在线 OTA（空中升级）跨大版本升级。准备从 2.x 切换到 3.0 或需要回退时，请先阅读[2.x 到 3.0 迁移指南](migration/2.x-to-3.0.md)。

## 3.0 预发布候选（全 10 板）

3.0 预发布候选在 [GitHub Releases](https://github.com/tangeai/xiaotai/releases) 持续发布，并随版附带完整的 `SHA256SUMS.txt` 校验清单。最新候选以 Releases 页面为准，例如 [v3.0.0-rc.4 发布说明与资产](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.4)（含全部 10 块板的 11 份交付件与校验文件，当前标注为**待实板验证**）。

> 下载任意 3.0 候选交付件后，请先对照同版 `SHA256SUMS.txt` 核验哈希，再按下表工具与地址写入。

| 平台 | 3.0 板卡 ID | 候选包格式 | 烧录工具与写入方式 | 关键注意与板卡指南 |
|---|---|---|---|---|
| ESP32-S3 | `lckfb-szpi-esp32s3` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；同实物 2.x 稳定 ID 为 `lckfb-esp32s3` · [指南](boards/lckfb-szpi-esp32s3/README.md) |
| ESP32-S3 | `m5stack-cores3-lite` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；3.0 文件名不带屏幕后缀 · [指南](boards/m5stack-cores3-lite/README.md) |
| ESP32-P4 | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；开发单槽与整片请勿混用 · [指南](boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md) |
| ESP32-P4 | `waveshare-esp32p4-touch-lcd-43c-v10` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；首启更新 C6 期间切勿断电 · [指南](boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md) |
| ESP32-C6 | `waveshare-esp32-c6-touch-amoled-1-8-v2` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；当前候选跳过语音测试 · [指南](boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.md) |
| ESP32-C3 | `xmini-c3-v3` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；当前候选跳过语音测试 · [指南](boards/xmini-c3-v3/README.md) |
| ESP32-S31 | `espressif-esp-mosaico-v3` | `*_app.bin` / `*.irisfw` | esptool `0x210000` 或 Vibe Mode ≥0.2.0 | **禁止写 `0x0`**，保护前 2 MiB 出厂系统 · [指南](boards/espressif-esp-mosaico-v3/README.md) |
| BK7258 | `lckfb-bk7258` | `*_all-app.bin` | BKFIL / 网页工具 `0x0` | 首刷先备份 RF 校准，禁全片擦除 · [指南](boards/lckfb-bk7258/README.md) |
| BK7258 | `mgkfb-bk7258` | `*_all-app.bin` | BKFIL / 网页工具 `0x0` | 首刷先备份 RF 校准，禁全片擦除 · [指南](boards/mgkfb-bk7258/README.md) |
| RV1106 | `luckfox-pico-ultra-w` | `*_usb.zip` | Windows ADB（先 `install.cmd check`） | 仅首装用 ZIP；已有设备用完整 `.tar` · [指南](boards/luckfox-pico-ultra-w/README.md) |

## 正式稳定版（v2.1 稳定线）

在电脑 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)，在 **小钛固件** 中按下方各板条目选择相同板型和版本。若在线目录缺少对应版本，下载本板完整镜像后切到 **本地 BIN** 从 `0x0` 写入，并用串口日志核对内嵌固件版本。OTA 版本由平台单独提供。

<a id="lckfb-bk7258"></a>

## 立创·实战派 BK7258

<img src="images/boards/lckfb-bk7258.webp" alt="立创·实战派 BK7258" width="280">

立创·实战派 BK7258 / LCKFB ShiZhanPai BK7258

| 变体 | 内嵌固件版本 | 完整烧录 BIN | 发布说明 |
|---|---|---|---|
| 默认 | `2.1.3+build.139` | [v2.1.3_lckfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.3/v2.1.3_lckfb-bk7258_all-app.bin) | [发布说明](https://github.com/tangeai/xiaotai/releases/tag/v2.1.3) |

[烧录步骤与开发板指南](boards/lckfb-bk7258/README.md)

<a id="lckfb-esp32s3"></a>

## 立创·实战派 ESP32-S3

<img src="images/boards/lckfb-esp32s3.webp" alt="立创·实战派 ESP32-S3" width="280">

立创·实战派 ESP32-S3 / LCKFB ShiZhanPai ESP32-S3

| 变体 | 内嵌固件版本 | 完整烧录 BIN | 发布说明 |
|---|---|---|---|
| V1.0.1 / N16R8 / ST7789 | `2.1.6+build.180` | [v2.1.6_lckfb-esp32s3_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.6/v2.1.6_lckfb-esp32s3_merged.bin) | [发布说明](https://github.com/tangeai/xiaotai/releases/tag/v2.1.6) |

上表对应 2.x 稳定工程（`lckfb-esp32s3`）。同一块实物的 3.0 共享工程板卡 ID 为 `lckfb-szpi-esp32s3`，详见[3.0 候选表](#30-预发布候选全-10-板)与[2.x 到 3.0 迁移指南](migration/2.x-to-3.0.md)。

[烧录步骤与开发板指南](boards/lckfb-esp32s3/README.md)

<a id="waveshare-esp32p4-touch-lcd-43c-v10"></a>

## 微雪 ESP32-P4-WIFI6-Touch-LCD-4.3

<img src="images/boards/waveshare-esp32p4-touch-lcd-43c-v10.webp" alt="微雪 ESP32-P4-WIFI6-Touch-LCD-4.3" width="280">

微雪 ESP32-P4-WIFI6-Touch-LCD-4.3 / Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3

适用于 **4.3 英寸屏、PCB V1.0**，请核对型号。

| 变体 | 内嵌固件版本 | 完整烧录 BIN | 发布说明 |
|---|---|---|---|
| 默认 | `2.1.3+build.99` | [v2.1.3_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.3/v2.1.3_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin) | [发布说明](https://github.com/tangeai/xiaotai/releases/tag/v2.1.3) |

[烧录步骤与开发板指南](boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md)

<a id="m5stack-cores3-lite"></a>

## M5Stack CoreS3-Lite

<img src="images/boards/m5stack-cores3-lite.webp" alt="M5Stack CoreS3-Lite" width="280">

M5Stack CoreS3-Lite / M5Stack CoreS3-Lite

适用于 CoreS3-Lite **K128-Lite / ILI9342C**，只需下载下面这一份完整镜像。

| 变体 | 内嵌固件版本 | 完整烧录 BIN | 发布说明 |
|---|---|---|---|
| ILI9342C | `2.1.6+build.319` | [v2.1.6_m5stack-cores3-lite_ili9342c_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.6/v2.1.6_m5stack-cores3-lite_ili9342c_merged.bin) | [发布说明](https://github.com/tangeai/xiaotai/releases/tag/v2.1.6) |

上表是 2.x 正式版。3.0 候选版仅保留单一 `default` 变体、文件名不带屏幕型号，见[3.0 候选表](#30-预发布候选全-10-板)与 [CoreS3-Lite 指南](boards/m5stack-cores3-lite/README.md#烧录)。

<a id="mgkfb-bk7258"></a>

## 觅感 AI 玩具开发板 BK7258

<img src="images/boards/mgkfb-bk7258.webp" alt="觅感 AI 玩具开发板 BK7258" width="280">

觅感 AI 玩具开发板 BK7258 / MGKFB AI Toy Development Board BK7258

适用于 **8 MiB Flash、双屏眼睛**开发板。

| 变体 | 内嵌固件版本 | 完整烧录 BIN | 发布说明 |
|---|---|---|---|
| 默认 | `2.1.3+build.81` | [v2.1.3_mgkfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.3/v2.1.3_mgkfb-bk7258_all-app.bin) | [发布说明](https://github.com/tangeai/xiaotai/releases/tag/v2.1.3) |

[烧录步骤与开发板指南](boards/mgkfb-bk7258/README.md)

## 历史固件归档

<!-- stable-releases:start -->
- [v2.1.6](https://github.com/tangeai/xiaotai/releases/tag/v2.1.6)
- [v2.1.5](https://github.com/tangeai/xiaotai/releases/tag/v2.1.5)
- [v2.1.4](https://github.com/tangeai/xiaotai/releases/tag/v2.1.4)
- [v2.1.3](https://github.com/tangeai/xiaotai/releases/tag/v2.1.3)
- [v2.1.2](https://github.com/tangeai/xiaotai/releases/tag/v2.1.2)
- [v2.1.0](https://github.com/tangeai/xiaotai/releases/tag/v2.1.0)
- [v2.0.0](https://github.com/tangeai/xiaotai/releases/tag/v2.0.0)
- [v1.2.0](https://github.com/tangeai/xiaotai/releases/tag/v1.2.0)
<!-- stable-releases:end -->

- [v1.0.0：五板历史完整 BIN](https://github.com/tangeai/xiaotai/releases/tag/v1.0.0)。
- [v1.1.0：五板历史完整 BIN](https://github.com/tangeai/xiaotai/releases/tag/v1.1.0)。立创 S3 的 build.68 有已知 AI SDK 问题，已标记为预发布。

归档保留实际内嵌版本与哈希，供复现历史使用。日常烧录请优先选择上方各板最新正式版或 3.0 候选版。

## 仅源码标签

这些标签保留对应版本的源码，目前没有 GitHub Release 或固件 BIN。

- [v2.1.1](https://github.com/tangeai/xiaotai/tree/v2.1.1)
- [v1.2.0-beta.3](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.3)
- [v1.2.0-beta.2](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.2)
- [v1.2.0-beta.1](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.1)

## 二次开发与源码构建

先阅读[架构与二次开发](../ARCHITECTURE.md)与[2.x 到 3.0 迁移指南](migration/2.x-to-3.0.md)，按各板指南安装锁定工具链，再按[源码编译说明](../README.md#从源码编译)通过 `python3 tools/build.py --board <board-id>` 构建。

复现统一发行时请检出对应版本 tag；复现旧版本源码使用归档发布说明中的提交 SHA。修改代码后按[测试说明](../tests/README.md)与[贡献指南](../CONTRIBUTING.md)完成验证。
