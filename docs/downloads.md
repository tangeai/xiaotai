# 固件下载与发布通道

[中文](downloads.md) · [English](downloads.en.md)

先核对实物型号和 PCB（印刷电路板）版次，再从 [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) **正式版（Latest）** 选择本板文件。下方保留五款板的 [2.x 归档](#正式稳定版v21-稳定线)。另见[统一发行规则](development/release-policy.md)。

## 烧录前安全须知

- **ESP32-S3 / P4 / C6 / C3 整片（`_merged.bin`）**：从 `0x0` 写入，会覆盖 NVS（非易失性存储）中的 Wi-Fi、绑定信息与服务发现地址；刷后需重新配网和绑定。微雪 P4 4.3 寸首次开机更新板载 C6 协处理器期间**切勿断电或拔线**。
- **ESP32-S31（乐鑫 ESP-Mosaico）**：**严禁从 `0x0` 整片烧录或全片擦除**。必须保留前 2 MiB 出厂系统与 `0x200000` 共享 NVS，仅写入应用槽 `0x210000`（`_app.bin`）或通过 Vibe Mode ≥0.2.0 安装 `.irisfw`。
- **BK7258（`_all-app.bin`）**：使用 BKFIL 从 `0x0` 写入。首刷前请先备份原厂 RF（射频）校准数据，**严禁全片擦除**。
- **RV1106 Linux（幸狐 Pico Ultra W）**：`_usb.zip` 仅供符合前提的设备通过 Windows ADB 首装（先运行 `install.cmd check`）；已有小钛设备升级必须使用同版本完整 `.tar`，不要拿首装 ZIP 覆盖。
- **跨系列升级提示**：3.0 不开放从 2.x 在线 OTA（空中升级）跨大版本升级。准备从 2.x 切换到 3.0 或需要回退时，请先阅读[2.x 到 3.0 迁移指南](migration/2.x-to-3.0.md)。

<a name="30-预发布候选全-10-板"></a>

## v3.0.0 正式版（全 10 板）

按下表选择板卡和写入方式，再到[文件清单](#sha-256)下载。Mosaico 两种文件择一。重启后核对运行期版本 `3.0.0`（build 1000）。

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 十板已编译，主机或 CI 已验证。正式版重新编译后未重跑实板，待实板验证。发布说明中的实板结果仅覆盖 rc.8 的立创 S3 与微雪 P4 4.3C 指定场景。

| 平台 | 3.0 板卡 ID | 文件格式 | 烧录工具与写入方式 | 关键注意与板卡指南 |
|---|---|---|---|---|
| ESP32-S3 | `lckfb-szpi-esp32s3` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；同实物 2.x 稳定 ID 为 `lckfb-esp32s3` · [指南](boards/lckfb-szpi-esp32s3/README.md) |
| ESP32-S3 | `m5stack-cores3-lite` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；3.0 文件名不带屏幕后缀 · [指南](boards/m5stack-cores3-lite/README.md) |
| ESP32-P4 | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；开发单槽与整片请勿混用 · [指南](boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md) |
| ESP32-P4 | `waveshare-esp32p4-touch-lcd-43c-v10` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；首启更新 C6 期间切勿断电 · [指南](boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md) |
| ESP32-C6 | `waveshare-esp32-c6-touch-amoled-1-8-v2` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；rc.4 跳过语音测试 · [指南](boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.md) |
| ESP32-C3 | `xmini-c3-v3` | `*_merged.bin` | 网页工具 / esptool `0x0` | 覆盖 NVS；rc.4 跳过语音测试 · [指南](boards/xmini-c3-v3/README.md) |
| ESP32-S31 | `espressif-esp-mosaico-v3` | `*_app.bin` / `*.irisfw` | esptool `0x210000` 或 Vibe Mode ≥0.2.0 | **禁止写 `0x0`**，保护前 2 MiB 出厂系统 · [指南](boards/espressif-esp-mosaico-v3/README.md) |
| BK7258 | `lckfb-bk7258` | `*_all-app.bin` | BKFIL `0x0` | 首刷先备份 RF 校准，禁全片擦除 · [指南](boards/lckfb-bk7258/README.md) |
| BK7258 | `mgkfb-bk7258` | `*_all-app.bin` | BKFIL `0x0` | 首刷先备份 RF 校准，禁全片擦除 · [指南](boards/mgkfb-bk7258/README.md) |
| RV1106 | `luckfox-pico-ultra-w` | `*_usb.zip` | Windows ADB（先 `install.cmd check`） | 仅首装用 ZIP；已有设备用完整 `.tar` · [指南](boards/luckfox-pico-ultra-w/README.md) |

### SHA-256

点击文件名到对应指南下载文件和清单。使用 `Get-FileHash -Algorithm SHA256 文件名` 或 `shasum -a 256 文件名` 分别核对。清单覆盖 11 件，清单自身的摘要见末行。任一不符就停止。

| 文件 | 字节数 | SHA-256 |
|---|---:|---|
| [v3.0.0_lckfb-szpi-esp32s3_merged.bin](boards/lckfb-szpi-esp32s3/README.md#烧录) | 6,037,088 | `7016dfa7a27c87a04963b83dd5074c4edf5eb5f351e0a3436d1739fc35a25c01` |
| [v3.0.0_m5stack-cores3-lite_merged.bin](boards/m5stack-cores3-lite/README.md#烧录) | 6,030,656 | `d2de1853fd505c3799fc47439643ee18e07142c0b7259450aace17b2153b828f` |
| [v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin](boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md#烧录) | 6,816,528 | `ca707c13364599042b789e5dd42b514a7e539e00508cb18294d2f15e7acb323d` |
| [v3.0.0_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin](boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md#烧录) | 8,850,816 | `eab5147e908c87ad597f9343b768fd346ce508b12a82be1a72ce5a8728e84f2d` |
| [v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin](boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.md#烧录) | 6,108,656 | `7add14cae81e1b9a64ad403b4a6c2f652d8461ce44cc97ea88ccd42d45db7ee7` |
| [v3.0.0_xmini-c3-v3_merged.bin](boards/xmini-c3-v3/README.md#烧录) | 2,168,592 | `cda76c9332c93f1c75dc179c23851259a45b1558b02df3100f508f4ff71a520c` |
| [v3.0.0_espressif-esp-mosaico-v3.irisfw](boards/espressif-esp-mosaico-v3/README.md#烧录) | 3,756,729 | `f632e5f6bbacb51d2f8a853deb9365199e5ff2899c56585ea001df7046ec6eb0` |
| [v3.0.0_espressif-esp-mosaico-v3_app.bin](boards/espressif-esp-mosaico-v3/README.md#烧录) | 5,990,608 | `0f223a78c7cd37c2e76a27f4cf21ab0daa9f6c69092eac6ba88010da8605f834` |
| [v3.0.0_lckfb-bk7258_all-app.bin](boards/lckfb-bk7258/README.md#烧录) | 2,992,000 | `f59e3870a3421a0f43c18ba4e603c856522335684acd0a2c83c98a0c876dc94f` |
| [v3.0.0_mgkfb-bk7258_all-app.bin](boards/mgkfb-bk7258/README.md#烧录) | 3,383,520 | `7a5c239db9c1b27931241e89bc13facb1bccc3b6edc79913fa61c4760a27f7f3` |
| [v3.0.0_luckfox-pico-ultra-w_usb.zip](boards/luckfox-pico-ultra-w/README.md#烧录与应用安装) | 3,737,032 | `05e0f239ce90e1bc5d0f4c8e090a716b5ffae50f65a4fadc5e152016c9971f44` |
| [v3.0.0_SHA256SUMS.txt](boards/README.md#sha-256) | 1,178 | `0a2cbe9d48291cd97fb252ce996f7119cfbc6a3f6a1d246483ded4d67f732376` |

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

上表对应 2.x 稳定工程（`lckfb-esp32s3`）。同一块实物的 3.0 共享工程板卡 ID 为 `lckfb-szpi-esp32s3`，详见[3.0 文件清单](#sha-256)与[2.x 到 3.0 迁移指南](migration/2.x-to-3.0.md)。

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

上表是 2.x 正式版。3.0 正式版仅保留单一 `default` 变体、文件名不带屏幕型号，见[3.0 文件清单](#sha-256)与 [CoreS3-Lite 指南](boards/m5stack-cores3-lite/README.md#烧录)。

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

归档保留实际内嵌版本与哈希，供复现历史使用。日常烧录请优先选择上方 v3.0.0 正式版。

## 仅源码标签

这些标签保留对应版本的源码，目前没有 GitHub Release 或固件 BIN。

- [v2.1.1](https://github.com/tangeai/xiaotai/tree/v2.1.1)
- [v1.2.0-beta.3](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.3)
- [v1.2.0-beta.2](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.2)
- [v1.2.0-beta.1](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.1)

## 二次开发与源码构建

先阅读[架构与二次开发](../ARCHITECTURE.md)与[2.x 到 3.0 迁移指南](migration/2.x-to-3.0.md)，按各板指南安装锁定工具链，再按[源码编译说明](../README.md#从源码编译)通过 `python3 tools/build.py --board <board-id>` 构建。

复现统一发行时请检出对应版本 tag；复现旧版本源码使用归档发布说明中的提交 SHA。修改代码后按[测试说明](../tests/README.md)与[贡献指南](../CONTRIBUTING.md)完成验证。
