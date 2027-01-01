# Supported Boards

[中文](README.md) · [English](README.en.md)

Check the model, display and printed circuit board (PCB) revision before opening the guide. A dash means there is no 2.x archive for that board.

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) (Latest) covers ten boards. Use the 3.0 board ID to [download the file and check SHA-256](../downloads.en.md#sha-256). Stop on a mismatch.

The LCKFB S3 has two projects for one board. Use [`lckfb-esp32s3`](lckfb-esp32s3/README.en.md) for 2.x or [`lckfb-szpi-esp32s3`](lckfb-szpi-esp32s3/README.en.md) for 3.0. The 10 models in the table below have 11 manifests.

| Model and guide | Hardware | 2.x archive | 3.0 board ID | v3.0.0 installation |
|---|---|---|---|---|
| [LCKFB S3](lckfb-szpi-esp32s3/README.en.md) | PCB V1.0.1 · ST7789 · 16 MB Flash / 8 MB PSRAM | [2.x](../downloads.en.md#lckfb-esp32s3) | `lckfb-szpi-esp32s3` | esptool `_merged.bin` @ `0x0` |
| [M5Stack CoreS3-Lite](m5stack-cores3-lite/README.en.md) | K128-Lite · ILI9342C · 16 MB Flash / 8 MB PSRAM | [2.x](../downloads.en.md#m5stack-cores3-lite) | `m5stack-cores3-lite` | esptool `_merged.bin` @ `0x0` |
| [Waveshare P4 3.5″](waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.en.md) | rev3 · ST7796 · 16 MB Flash / 32 MB PSRAM | — | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | esptool `_merged.bin` @ `0x0` |
| [Waveshare P4 4.3C](waveshare-esp32p4-touch-lcd-43c-v10/README.en.md) | PCB V1.0 · ST7701 · 32 MB Flash / 32 MB PSRAM | [2.x](../downloads.en.md#waveshare-esp32p4-touch-lcd-43c-v10) | `waveshare-esp32p4-touch-lcd-43c-v10` | esptool `_merged.bin` @ `0x0` |
| [Waveshare C6 1.8″](waveshare-esp32-c6-touch-amoled-1-8-v2/README.en.md) | V2 · CST820 · 16 MB Flash / no PSRAM | — | `waveshare-esp32-c6-touch-amoled-1-8-v2` | esptool `_merged.bin` @ `0x0` |
| [Xmini C3 V3](xmini-c3-v3/README.en.md) | SSD1306 · 16 MB Flash / no PSRAM | — | `xmini-c3-v3` | esptool `_merged.bin` @ `0x0` |
| [Espressif Mosaico S31](espressif-esp-mosaico-v3/README.en.md) | V1.0 / V1.2 · 480×480 | — | `espressif-esp-mosaico-v3` | `_app.bin` @ `0x210000` / `.irisfw` |
| [LCKFB BK7258](lckfb-bk7258/README.en.md) | FT6336 · 8 MiB Flash / 16 MiB PSRAM | [2.x](../downloads.en.md#lckfb-bk7258) | `lckfb-bk7258` | BKFIL `_all-app.bin` @ `0x0` |
| [MGKFB BK7258](mgkfb-bk7258/README.en.md) | 2 × GC9D01 · 8 MiB Flash / 16 MiB PSRAM | [2.x](../downloads.en.md#mgkfb-bk7258) | `mgkfb-bk7258` | BKFIL `_all-app.bin` @ `0x0` |
| [Luckfox Pico Ultra W](luckfox-pico-ultra-w/README.en.md) | RV1106 · eMMC · MIS5001 | — | `luckfox-pico-ultra-w` | Windows first install `_usb.zip` |

**Back up first.** All six merged ESP images overwrite nonvolatile storage (NVS). Set up Wi-Fi and bind again. To keep settings during development, read back the partition table and check the application slot in the board guide. Flash and external RAM (PSRAM) sizes come from the manifests.

- Never erase Mosaico or write at `0x0`. Use the BIN for an application-only update. Unsigned IrisFW requires compatible Vibe Mode recovery ≥ 0.2.0 and also updates the partition table sector.
- Keep radio calibration and factory data on both BK7258 boards. Their images are board-specific.
- Luckfox requires the vendor's Buildroot 250607. To update XiaoTai, use a complete `.tar`. See [installation](../../boards/luckfox/pico-ultra-w/flash.en.md).

### SHA-256

[v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt)

SHA-256 `0a2cbe9d48291cd97fb252ce996f7119cfbc6a3f6a1d246483ded4d67f732376`

All ten [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) builds passed host checks. Hardware validation of the rebuilt images is pending. The release notes report hardware tests on rc.8 for specific LCKFB S3 and Waveshare P4 4.3C scenarios only.

### Historical records

**Validation scope**　The release records builds and host package checks for all ten rc.4 targets (`31507dd2`, build 4). Hardware validation is pending for all ten. Voice tests were skipped on the standalone C6 and Xmini C3. CoreS3-Lite and P4 3.5″ results on `49eda131` apply only to that earlier build.

## Unreleased boards

Neither board has a v3.0.0 release package. Hardware validation is pending for both.

| Model and guide | Board ID | Hardware and support |
|---|---|---|
| [LCKFB SZPI ESP32-S31 Pioneer Edition (Chinese)](lckfb-szpi-esp32s31/README.md) | `lckfb-szpi-esp32s31` | V1.3 · 320×240 touchscreen · button · ES8389 · Wi-Fi · 16 MB Flash / 16 MB PSRAM. No camera or hardware AEC. The 3.1 single-slot build has compiled. Do not use S3 firmware or dual-slot OTA. |
| [Byle ACE86S Module + Baseboard V3 (Chinese)](ace86s-baseboard-v3/README.md) | `ace86s-baseboard-v3` | BR28 · one microphone · internal DAC echo reference · PB1 button · BK7238 module. No display or camera. Memory sizes are unconfirmed. Diagnostics only. |

## Renamed board IDs

Directory names and board IDs follow the vendor's official model name. A hardware revision stays in the name only when its pinout is incompatible with other revisions of the same model; otherwise it is recorded only in `revision` in `board.json`. Use this table to translate older documents, logs or build directories.

| Official model | Old ID | New ID | Old directory | New directory |
|---|---|---|---|---|
| ESP32-P4-WIFI6-Touch-LCD-3.5 | `waveshare-p4-rev3-v3` | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | `boards/waveshare/p4-rev3-v3` | `boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5` |
| LCKFB ESP32-S3 | `lckfb-szpi-esp32s3-v3` | `lckfb-szpi-esp32s3` | `boards/lckfb/szpi-esp32s3-v3` | `boards/lckfb/szpi-esp32s3` |
| Xmini-C3 V3 | `xmini-c3-v3-v3` | `xmini-c3-v3` | `boards/xmini/c3-v3-v3` | `boards/xmini/c3-v3` |

For new boards, see [board capabilities and interaction (Chinese)](../framework/board-capability-and-display-guide.md) and [documentation requirements](../../CONTRIBUTING.en.md#documentation-requirements). Update the manifest and both guides. Photos must match the revision and display size.
