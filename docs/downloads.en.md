# Firmware Downloads and Release Channels

[中文](downloads.md) · [English](downloads.en.md)

Match the model and printed circuit board (PCB) revision before choosing a file from [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) **(Latest)**. The [2.x archive](#stable-releases-v21-line) covers five boards. See the [release policy](development/release-policy.en.md).

## Flashing safety notes

- **ESP32-S3 / P4 / C6 / C3 full images (`_merged.bin`)**: Flashed at `0x0`, overwriting Wi-Fi credentials, device binding, and discovery settings in NVS. Re-provision and rebind after flashing. On Waveshare P4 4.3-inch, **never cut power** during the first-boot C6 co-processor update.
- **ESP32-S31 (Espressif ESP-Mosaico)**: **Never flash a full image at `0x0` or run a full-chip erase.** Preserve the first 2 MiB factory system and shared NVS at `0x200000`; write only `main_app` at `0x210000` (`_app.bin`) or install `.irisfw` via Vibe Mode ≥0.2.0.
- **BK7258 (`_all-app.bin`)**: Flash at `0x0` via BKFIL. Back up factory RF calibration data before your first flash and **never run a full-chip erase**.
- **RV1106 Linux (Luckfox Pico Ultra W)**: `_usb.zip` is for initial Windows ADB installation only (run `install.cmd check` first). Existing XiaoTai devices must update with a matching full `.tar` bundle, not the initial-install ZIP.
- **Cross-series upgrades**: Online OTA upgrades from 2.x to 3.0 are not supported. Read the [2.x to 3.0 migration guide](migration/2.x-to-3.0.en.md) before switching tracks or rolling back.

<a name="30-pre-release-candidates-all-10-boards"></a>

## v3.0.0 stable release (all 10 boards)

Choose a board and write method below, then [download the file](#sha-256). Pick only one Mosaico format. After reboot, check for `3.0.0` (build 1000).

All ten [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) builds passed host checks. Hardware validation of the rebuilt images is pending. The release notes report hardware tests on rc.8 for specific LCKFB S3 and Waveshare P4 4.3C scenarios only.

| Platform | 3.0 Board ID | Deliverable format | Tool & write target | Safety notes & guide |
|---|---|---|---|---|
| ESP32-S3 | `lckfb-szpi-esp32s3` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; 2.x stable ID for the same board is `lckfb-esp32s3` · [Guide](boards/lckfb-szpi-esp32s3/README.en.md) |
| ESP32-S3 | `m5stack-cores3-lite` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; 3.0 filenames omit panel suffix · [Guide](boards/m5stack-cores3-lite/README.en.md) |
| ESP32-P4 | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; do not mix dev app-only steps with full image · [Guide](boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.en.md) |
| ESP32-P4 | `waveshare-esp32p4-touch-lcd-43c-v10` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; keep powered during first-boot C6 update · [Guide](boards/waveshare-esp32p4-touch-lcd-43c-v10/README.en.md) |
| ESP32-C6 | `waveshare-esp32-c6-touch-amoled-1-8-v2` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; rc.4 skipped voice tests · [Guide](boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.en.md) |
| ESP32-C3 | `xmini-c3-v3` | `*_merged.bin` | Web flasher / esptool `0x0` | Overwrites NVS; rc.4 skipped voice tests · [Guide](boards/xmini-c3-v3/README.en.md) |
| ESP32-S31 | `espressif-esp-mosaico-v3` | `*_app.bin` / `*.irisfw` | esptool `0x210000` or Vibe Mode ≥0.2.0 | **Never flash `0x0`**; preserves first 2 MiB factory system · [Guide](boards/espressif-esp-mosaico-v3/README.en.md) |
| BK7258 | `lckfb-bk7258` | `*_all-app.bin` | BKFIL `0x0` | Back up RF calibration first; never full-chip erase · [Guide](boards/lckfb-bk7258/README.en.md) |
| BK7258 | `mgkfb-bk7258` | `*_all-app.bin` | BKFIL `0x0` | Back up RF calibration first; never full-chip erase · [Guide](boards/mgkfb-bk7258/README.en.md) |
| RV1106 | `luckfox-pico-ultra-w` | `*_usb.zip` | Windows ADB (`install.cmd check` first) | ZIP for first install only; use full `.tar` to update · [Guide](boards/luckfox-pico-ultra-w/README.en.md) |

### SHA-256

Follow the filename to the board guide for the file and checksum list. Run `Get-FileHash -Algorithm SHA256 FILE` or `shasum -a 256 FILE` on each. The list covers 11 files. Its own digest is in the last row. Stop on any mismatch.

| File | Bytes | SHA-256 |
|---|---:|---|
| [v3.0.0_lckfb-szpi-esp32s3_merged.bin](boards/lckfb-szpi-esp32s3/README.en.md#flashing) | 6,037,088 | `7016dfa7a27c87a04963b83dd5074c4edf5eb5f351e0a3436d1739fc35a25c01` |
| [v3.0.0_m5stack-cores3-lite_merged.bin](boards/m5stack-cores3-lite/README.en.md#flashing) | 6,030,656 | `d2de1853fd505c3799fc47439643ee18e07142c0b7259450aace17b2153b828f` |
| [v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin](boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.en.md#flashing) | 6,816,528 | `ca707c13364599042b789e5dd42b514a7e539e00508cb18294d2f15e7acb323d` |
| [v3.0.0_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin](boards/waveshare-esp32p4-touch-lcd-43c-v10/README.en.md#flashing) | 8,850,816 | `eab5147e908c87ad597f9343b768fd346ce508b12a82be1a72ce5a8728e84f2d` |
| [v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin](boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.en.md#flashing) | 6,108,656 | `7add14cae81e1b9a64ad403b4a6c2f652d8461ce44cc97ea88ccd42d45db7ee7` |
| [v3.0.0_xmini-c3-v3_merged.bin](boards/xmini-c3-v3/README.en.md#flashing) | 2,168,592 | `cda76c9332c93f1c75dc179c23851259a45b1558b02df3100f508f4ff71a520c` |
| [v3.0.0_espressif-esp-mosaico-v3.irisfw](boards/espressif-esp-mosaico-v3/README.en.md#flashing) | 3,756,729 | `f632e5f6bbacb51d2f8a853deb9365199e5ff2899c56585ea001df7046ec6eb0` |
| [v3.0.0_espressif-esp-mosaico-v3_app.bin](boards/espressif-esp-mosaico-v3/README.en.md#flashing) | 5,990,608 | `0f223a78c7cd37c2e76a27f4cf21ab0daa9f6c69092eac6ba88010da8605f834` |
| [v3.0.0_lckfb-bk7258_all-app.bin](boards/lckfb-bk7258/README.en.md#flashing) | 2,992,000 | `f59e3870a3421a0f43c18ba4e603c856522335684acd0a2c83c98a0c876dc94f` |
| [v3.0.0_mgkfb-bk7258_all-app.bin](boards/mgkfb-bk7258/README.en.md#flashing) | 3,383,520 | `7a5c239db9c1b27931241e89bc13facb1bccc3b6edc79913fa61c4760a27f7f3` |
| [v3.0.0_luckfox-pico-ultra-w_usb.zip](boards/luckfox-pico-ultra-w/README.en.md#install-the-application) | 3,737,032 | `05e0f239ce90e1bc5d0f4c8e090a716b5ffae50f65a4fadc5e152016c9971f44` |
| [v3.0.0_SHA256SUMS.txt](boards/README.en.md#sha-256) | 1,178 | `0a2cbe9d48291cd97fb252ce996f7119cfbc6a3f6a1d246483ded4d67f732376` |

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

The table above is the 2.x stable project (`lckfb-esp32s3`). The 3.0 shared-project board ID for the same hardware is `lckfb-szpi-esp32s3`; see the [3.0 files](#sha-256) and [2.x to 3.0 migration guide](migration/2.x-to-3.0.en.md).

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

The table lists the stable 2.x image. 3.0 uses a single `default` variant without the panel suffix; see the [3.0 files](#sha-256) and [CoreS3-Lite guide](boards/m5stack-cores3-lite/README.en.md#flashing).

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

Archives preserve embedded versions and checksums for reproduction. Use the v3.0.0 files above for normal flashing.

## Source-only tags

These tags preserve source trees without a GitHub Release or firmware BIN.

- [v2.1.1](https://github.com/tangeai/xiaotai/tree/v2.1.1)
- [v1.2.0-beta.3](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.3)
- [v1.2.0-beta.2](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.2)
- [v1.2.0-beta.1](https://github.com/tangeai/xiaotai/tree/v1.2.0-beta.1)

## Development and source builds

Read [Architecture and development](../ARCHITECTURE.en.md) and the [2.x to 3.0 migration guide](migration/2.x-to-3.0.en.md), install the pinned toolchain from your board guide, and build with `python3 tools/build.py --board <board-id>` per [Build from source](../README.en.md#build-from-source).

Check out the exact version tag to reproduce a release, or use the source commit SHA from archived release notes. Validate changes per [Testing](../tests/README.en.md) and [Contributing](../CONTRIBUTING.en.md).
