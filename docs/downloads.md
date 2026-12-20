# 固件下载与开发入口

[中文](downloads.md) · [English](downloads.en.md)

请按对应板卡条目选择当前正式固件。每个条目链接到该版本的发布说明、验收范围和 SHA-256 校验值。

[发布规范](development/release-policy.md)

在电脑上用 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)。以各板条目为准，在烧录工具里选相同板型和版本的 **小钛固件**。若在线目录缺少对应版本，下载与板型、屏幕匹配的完整镜像，再用 **本地 BIN** 打开。OTA 版本由平台单独提供。

ESP32 镜像以 `_merged.bin` 结尾，BK7258 镜像以 `_all-app.bin` 结尾，两者都从 `0x0` 写入。ESP32 完整镜像会覆盖 NVS 中的 Wi-Fi 和绑定信息。BK7258 烧录前请备份原厂校准数据，避免全片擦除。

请按各板条目中的内嵌版本核对启动日志。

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

[烧录步骤与开发板指南](boards/m5stack-cores3-lite/README.md)

<a id="mgkfb-bk7258"></a>

## 觅感 AI 玩具开发板 BK7258

<img src="images/boards/mgkfb-bk7258.webp" alt="觅感 AI 玩具开发板 BK7258" width="280">

觅感 AI 玩具开发板 BK7258 / MGKFB AI Toy Development Board BK7258

适用于 **8 MiB Flash、双屏眼睛**开发板。

| 变体 | 内嵌固件版本 | 完整烧录 BIN | 发布说明 |
|---|---|---|---|
| 默认 | `2.1.3+build.81` | [v2.1.3_mgkfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.3/v2.1.3_mgkfb-bk7258_all-app.bin) | [发布说明](https://github.com/tangeai/xiaotai/releases/tag/v2.1.3) |

[烧录步骤与开发板指南](boards/mgkfb-bk7258/README.md)

<a id="custom-esp32s3-phone"></a>

## 自组 ESP32-S3 Phone

<!-- source-only -->
该板目前仅支持[从源码编译](boards/custom-esp32s3-phone/README.md)。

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

归档保留实际内嵌版本与哈希，供复现历史使用。请按上表选择对应板卡的固件版本。

## 仅源码标签

这些标签保留对应版本的源码，目前没有 GitHub Release 或固件 BIN。

- [v2.1.1](https://github.com/tangeai/xiaotai/tree/v2.1.1)
- [v1.2.0-beta.3](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.3)
- [v1.2.0-beta.2](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.2)
- [v1.2.0-beta.1](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.1)

## 二次开发

先阅读[架构与二次开发](../ARCHITECTURE.md)，工具链、SDK、原生工程、编译与调试步骤见各板指南。
按[源码编译说明](../README.md#从源码编译)获取仓库，使用 `tools/build.py --board <board-id>` 构建；
M5 还需选择对应屏幕变体。

复现统一发行时检出版本 tag。复现旧源码使用归档发布记录中的提交 SHA。
主分支可能包含尚未发布的修改。

在线功能依赖绑定与信令平台、TiRTC 以及所用的 AI 或微信服务。服务地址和授权配置见
[项目说明](../README.md)。修改固件后按[测试说明](../tests/README.md)验证，提交和发布按
[贡献指南](../CONTRIBUTING.md)执行。
