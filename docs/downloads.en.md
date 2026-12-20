# Firmware downloads and development

[中文](downloads.md) · [English](downloads.en.md)

Choose the current stable firmware from your board's entry. Each entry links to that release's notes, validation scope, and SHA-256 checksums.

[Release policy](development/release-policy.en.md)

Open the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) in desktop Chrome or Edge. For **Xiaotai firmware**, select the board and version listed in your board's entry below.

If the online catalog lacks that version, download the full image for your board and display and open it under **Local BIN**. The platform distributes OTA versions separately.

Use the complete image for your board and display variant. ESP32 files end in `_merged.bin` and BK7258 files in `_all-app.bin`. Both start at `0x0`.

An ESP32 full image overwrites Wi-Fi and binding settings in NVS. For BK7258, back up the factory calibration data before flashing and avoid a full-chip erase.

Check the boot log against the embedded version for your board.

<a id="lckfb-bk7258"></a>

## LCKFB ShiZhanPai BK7258

<img src="images/boards/lckfb-bk7258.webp" alt="LCKFB ShiZhanPai BK7258" width="280">

立创·实战派 BK7258 / LCKFB ShiZhanPai BK7258

| Variant | Embedded firmware identity | Complete BIN | Release notes |
|---|---|---|---|
| Default | `2.1.3+build.139` | [v2.1.3_lckfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.3/v2.1.3_lckfb-bk7258_all-app.bin) | [Release notes](https://github.com/tangeai/xiaotai/releases/tag/v2.1.3) |

[Flashing and board guide](boards/lckfb-bk7258/README.en.md)

<a id="lckfb-esp32s3"></a>

## LCKFB ShiZhanPai ESP32-S3

<img src="images/boards/lckfb-esp32s3.webp" alt="LCKFB ShiZhanPai ESP32-S3" width="280">

立创·实战派 ESP32-S3 / LCKFB ShiZhanPai ESP32-S3

| Variant | Embedded firmware identity | Complete BIN | Release notes |
|---|---|---|---|
| V1.0.1 / N16R8 / ST7789 | `2.1.6+build.180` | [v2.1.6_lckfb-esp32s3_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.6/v2.1.6_lckfb-esp32s3_merged.bin) | [Release notes](https://github.com/tangeai/xiaotai/releases/tag/v2.1.6) |

[Flashing and board guide](boards/lckfb-esp32s3/README.en.md)

<a id="waveshare-esp32p4-touch-lcd-43c-v10"></a>

## Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3

<img src="images/boards/waveshare-esp32p4-touch-lcd-43c-v10.webp" alt="Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3" width="280">

微雪 ESP32-P4-WIFI6-Touch-LCD-4.3 / Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3

For the 4.3-inch display and **PCB V1.0**.

| Variant | Embedded firmware identity | Complete BIN | Release notes |
|---|---|---|---|
| Default | `2.1.3+build.99` | [v2.1.3_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.3/v2.1.3_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin) | [Release notes](https://github.com/tangeai/xiaotai/releases/tag/v2.1.3) |

[Flashing and board guide](boards/waveshare-esp32p4-touch-lcd-43c-v10/README.en.md)

<a id="m5stack-cores3-lite"></a>

## M5Stack CoreS3-Lite

<img src="images/boards/m5stack-cores3-lite.webp" alt="M5Stack CoreS3-Lite" width="280">

M5Stack CoreS3-Lite / M5Stack CoreS3-Lite

For CoreS3-Lite **K128-Lite / ILI9342C**. Download the single complete image below.

| Variant | Embedded firmware identity | Complete BIN | Release notes |
|---|---|---|---|
| ILI9342C | `2.1.6+build.319` | [v2.1.6_m5stack-cores3-lite_ili9342c_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.6/v2.1.6_m5stack-cores3-lite_ili9342c_merged.bin) | [Release notes](https://github.com/tangeai/xiaotai/releases/tag/v2.1.6) |

[Flashing and board guide](boards/m5stack-cores3-lite/README.en.md)

<a id="mgkfb-bk7258"></a>

## MGKFB AI Toy Development Board BK7258

<img src="images/boards/mgkfb-bk7258.webp" alt="MGKFB AI Toy Development Board BK7258" width="280">

觅感 AI 玩具开发板 BK7258 / MGKFB AI Toy Development Board BK7258

For the **8 MiB Flash, dual-eye-display** board.

| Variant | Embedded firmware identity | Complete BIN | Release notes |
|---|---|---|---|
| Default | `2.1.3+build.81` | [v2.1.3_mgkfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.3/v2.1.3_mgkfb-bk7258_all-app.bin) | [Release notes](https://github.com/tangeai/xiaotai/releases/tag/v2.1.3) |

[Flashing and board guide](boards/mgkfb-bk7258/README.en.md)

<a id="custom-esp32s3-phone"></a>

## Custom ESP32-S3 Phone

<!-- source-only -->
This board is currently available as a [source build](boards/custom-esp32s3-phone/README.en.md).

## Historical firmware archives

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

- [v1.0.0: five historical complete BINs](https://github.com/tangeai/xiaotai/releases/tag/v1.0.0).
- [v1.1.0: five historical complete BINs](https://github.com/tangeai/xiaotai/releases/tag/v1.1.0). LCKFB S3 build.68 has a known AI SDK issue; marked as a pre-release.

Archives retain actual embedded versions and hashes for historical reproduction. Use the table for your board when choosing firmware.

## Source-only tags

These tags have no GitHub Release or firmware BIN.

- [v2.1.1](https://github.com/tangeai/xiaotai/tree/v2.1.1)
- [v1.2.0-beta.3](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.3)
- [v1.2.0-beta.2](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.2)
- [v1.2.0-beta.1](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.1)

## Development

Start with [Architecture](../ARCHITECTURE.en.md) and the board guides for SDKs, native project paths, build and debugging steps. Use [source setup](../README.en.md#build-from-source) and `tools/build.py --board <board-id>`; select the correct M5 screen variant.

For unified distributions, check out the version tag. Use source commit SHAs from archived release records. The main branch may contain unreleased changes.

Online features depend on binding/signaling, TiRTC, and the AI or WeChat services used. Configure service addresses and credentials as described in the [project overview](../README.en.md). Validate modified firmware using [Testing](../tests/README.en.md) and follow [Contributing](../CONTRIBUTING.en.md).
