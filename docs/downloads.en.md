# Firmware Downloads and Release Channels

[中文](downloads.md) · [English](downloads.en.md)

This page lists both **stable releases (`v2.1` line, 5 hardware-verified boards)** and **3.0 pre-release candidates (all 10 boards)**. Always match your exact model, PCB revision, and the [unified release policy](development/release-policy.en.md) before flashing.

| Channel | Best for | Coverage | Validation status & link |
|---|---|---|---|
| **Stable releases** | Ready-to-use daily operation | 5 released boards (`v2.1.3` / `v2.1.6`) | **Hardware verified** (per each release's notes) → [Stable board entries below](#stable-releases-v21-line) |
| **3.0 pre-release candidates** | Trying the 3.0 architecture & development | All 10 boards (ESP32 family + BK7258 + RV1106) | **Pending hardware validation** (isolated builds & host checks passed) → [3.0 pre-release candidates](#30-pre-release-candidates-all-10-boards) |

## Flashing safety notes

- **ESP32-S3 / P4 / C6 / C3 full images (`_merged.bin`)**: Flashed at `0x0`, overwriting Wi-Fi credentials, device binding, and discovery settings in NVS. Re-provision and rebind after flashing. On Waveshare P4 4.3-inch, **never cut power** during the first-boot C6 co-processor update.
- **ESP32-S31 (Espressif ESP-Mosaico)**: **Never flash a full image at `0x0` or run a full-chip erase.** Preserve the first 2 MiB factory system and shared NVS at `0x200000`; write only `main_app` at `0x210000` (`_app.bin`) or install `.irisfw` via Vibe Mode ≥0.2.0.
- **BK7258 (`_all-app.bin`)**: Flash at `0x0` via BKFIL or the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/). Back up factory RF calibration data before your first flash and **never run a full-chip erase**.
- **RV1106 Linux (Luckfox Pico Ultra W)**: `_usb.zip` is for initial Windows ADB installation only (run `install.cmd check` first). Existing XiaoTai devices must update with a matching full `.tar` bundle, not the initial-install ZIP.
- **Cross-series upgrades**: Online OTA upgrades from 2.x to 3.0 are not supported. Read the [2.x to 3.0 migration guide](migration/2.x-to-3.0.en.md) before switching tracks or rolling back.

## 3.0 pre-release candidates (all 10 boards)

3.0 pre-release candidates are published on [GitHub Releases](https://github.com/tangeai/xiaotai/releases) together with `SHA256SUMS.txt`.

Check Releases for the latest build—for example, [v3.0.0-rc.4 release notes and assets](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.4) (11 deliverables across all 10 boards; currently **pending hardware validation**).

> Verify every downloaded 3.0 artifact against its release `SHA256SUMS.txt` before flashing with the tool and offset listed below.

| Platform | 3.0 Board ID | Deliverable format | Tool & write target | Safety notes & guide |
|---|---|---|---|---|
| ESP32-S3 | `lckfb-szpi-esp32s3` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; 2.x stable ID for the same board is `lckfb-esp32s3` · [Guide (Chinese)](boards/lckfb-szpi-esp32s3/README.md) |
| ESP32-S3 | `m5stack-cores3-lite` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; 3.0 filenames omit panel suffix · [Guide](boards/m5stack-cores3-lite/README.en.md) |
| ESP32-P4 | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; do not mix dev app-only steps with full image · [Guide (Chinese)](boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md) |
| ESP32-P4 | `waveshare-esp32p4-touch-lcd-43c-v10` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; keep powered during first-boot C6 update · [Guide](boards/waveshare-esp32p4-touch-lcd-43c-v10/README.en.md) |
| ESP32-C6 | `waveshare-esp32-c6-touch-amoled-1-8-v2` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; voice tests skipped in current candidate · [Guide (Chinese)](boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.md) |
| ESP32-C3 | `xmini-c3-v3` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; voice tests skipped in current candidate · [Guide (Chinese)](boards/xmini-c3-v3/README.md) |
| ESP32-S31 | `espressif-esp-mosaico-v3` | `*_app.bin` / `*.irisfw` | esptool `0x210000` or Vibe Mode ≥0.2.0 | **Never flash `0x0`**; preserves first 2 MiB factory system · [Guide (Chinese)](boards/espressif-esp-mosaico-v3/README.md) |
| BK7258 | `lckfb-bk7258` | `*_all-app.bin` | BKFIL / web flasher `0x0` | Back up RF calibration first; never full-chip erase · [Guide](boards/lckfb-bk7258/README.en.md) |
| BK7258 | `mgkfb-bk7258` | `*_all-app.bin` | BKFIL / web flasher `0x0` | Back up RF calibration first; never full-chip erase · [Guide](boards/mgkfb-bk7258/README.en.md) |
| RV1106 | `luckfox-pico-ultra-w` | `*_usb.zip` | Windows ADB (`install.cmd check` first) | ZIP for first install only; use full `.tar` to update · [Guide](boards/luckfox-pico-ultra-w/README.en.md) |

## Stable releases (v2.1 line)

Open the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) in desktop Chrome or Edge and choose the board and version listed below under **Xiaotai firmware**.

If the online catalog lacks that build, download the complete image below, open it under **Local BIN** at `0x0`, and check the embedded version in the boot log. OTA builds are distributed separately by the platform.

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

The table above is the 2.x stable project (`lckfb-esp32s3`). The 3.0 shared-project board ID for the same hardware is `lckfb-szpi-esp32s3`; see the [3.0 candidate table](#30-pre-release-candidates-all-10-boards) and [2.x to 3.0 migration guide](migration/2.x-to-3.0.en.md).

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

The table lists the stable 2.x image. 3.0 candidates use a single `default` variant without the panel suffix; see the [3.0 candidate table](#30-pre-release-candidates-all-10-boards) and [CoreS3-Lite guide](boards/m5stack-cores3-lite/README.en.md#flashing).

<a id="mgkfb-bk7258"></a>

## MGKFB AI Toy Development Board BK7258

<img src="images/boards/mgkfb-bk7258.webp" alt="MGKFB AI Toy Development Board BK7258" width="280">

觅感 AI 玩具开发板 BK7258 / MGKFB AI Toy Development Board BK7258

For the **8 MiB Flash, dual-eye-display** board.

| Variant | Embedded firmware identity | Complete BIN | Release notes |
|---|---|---|---|
| Default | `2.1.3+build.81` | [v2.1.3_mgkfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v2.1.3/v2.1.3_mgkfb-bk7258_all-app.bin) | [Release notes](https://github.com/tangeai/xiaotai/releases/tag/v2.1.3) |

[Flashing and board guide](boards/mgkfb-bk7258/README.en.md)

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
- [v1.1.0: five historical complete BINs](https://github.com/tangeai/xiaotai/releases/tag/v1.1.0). LCKFB S3 build.68 has a known AI SDK issue and is marked as a pre-release.

Archives preserve embedded versions and checksums for reproduction. Use the stable entries or the 3.0 candidate table above for normal flashing.

## Source-only tags

These tags preserve source trees without a GitHub Release or firmware BIN.

- [v2.1.1](https://github.com/tangeai/xiaotai/tree/v2.1.1)
- [v1.2.0-beta.3](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.3)
- [v1.2.0-beta.2](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.2)
- [v1.2.0-beta.1](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.1)

## Development and source builds

Read [Architecture and development](../ARCHITECTURE.en.md) and the [2.x to 3.0 migration guide](migration/2.x-to-3.0.en.md), install the pinned toolchain from your board guide, and build with `python3 tools/build.py --board <board-id>` per [Build from source](../README.en.md#build-from-source).

Check out the exact version tag to reproduce a release, or use the source commit SHA from archived release notes. Validate changes per [Testing](../tests/README.en.md) and [Contributing](../CONTRIBUTING.en.md).
