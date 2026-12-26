# Supported Boards

[中文](README.md) · [English](README.en.md)

## Lierda OpenKit

[Build and verification guide (Chinese)](../openkit.md). These cellular targets are under development. Images built from this branch are pending hardware validation.

| Board | Board ID | Display | Connectivity |
|---|---|---|---|
| [EC718PM Lite](nt26f6d0-lite/README.md) | `nt26f6d0-lite` | 128 × 64 OLED | 4G |
| [EC718PM Pro](nt26f6d0-pro/README.md) | `nt26f6d0-pro` | 320 × 240 LCD | 4G |
| [EC718HM Pro](nt26f9d0-pro/README.md) | `nt26f9d0-pro` | 320 × 240 LCD | 4G |

## Other boards

Check the physical model, choose matching firmware from [Downloads](../downloads.en.md), and follow that board's flashing guide.

This page follows `boards/*/*/board.json`. Board IDs are permanent identities in builds, packages, and logs. Check the full model and PCB revision; firmware for the same chip is not necessarily interchangeable.

AEC means acoustic echo cancellation. Flash is nonvolatile storage; PSRAM provides large runtime buffers for media.

[Firmware downloads](../downloads.en.md) maintains current releases. Board guides identify supported hardware, then explain flashing tools, flashing steps, and first use, followed by split-file flashing, source builds, and hardware parameters.

USB ports, download mode, flash addresses, and image counts are board-specific.

| Board ID | Vendor and model | Platform | Resources | Features | Hardware record | Links |
|---|---|---|---|---|---|---|
| `lckfb-esp32s3` | LCKFB ESP32-S3 (ESP32-S3-WROOM-1-N16R8, PCB V1.0.1) | ESP32-S3 / ESP-IDF 6.1.1 | 16 MB Flash / 8 MB PSRAM | AEC, audio, display, touch, camera, Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#lckfb-esp32s3) · [Guide](lckfb-esp32s3/README.en.md) |
| `waveshare-esp32p4-touch-lcd-43c-v10` | Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (PCB V1.0) | ESP32-P4 / ESP-IDF 6.1.1 | 32 MB Flash / 32 MB PSRAM | AEC, audio, display, touch, camera, Hosted Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#waveshare-esp32p4-touch-lcd-43c-v10) · [Guide](waveshare-esp32p4-touch-lcd-43c-v10/README.en.md) |
| `lckfb-bk7258` | LCKFB BK7258 | BK7258 / Beken AVDK | 8 MiB Flash / 16 MiB PSRAM / 640 KiB SRAM (build configuration) | Audio, display, touch, H.264 camera, Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#lckfb-bk7258) · [Guide](lckfb-bk7258/README.en.md) |
| `m5stack-cores3-lite` | M5Stack CoreS3-Lite (K128-Lite / ILI9342C display) | ESP32-S3 / ESP-IDF 6.1.1 | 16 MB Flash / 8 MB PSRAM | AEC, audio, touchscreen, GC0308, Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#m5stack-cores3-lite) · [Guide](m5stack-cores3-lite/README.en.md) |
| `mgkfb-bk7258` | MGKFB AI Toy Development Board BK7258 (PCB revision unconfirmed) | BK7258 / AVDK SMP | 8 MiB Flash (user-confirmed) / 16 MiB PSRAM | Dual eye displays, buttons, audio, H.264 camera, Wi-Fi | Dual eye displays validated on hardware | [Firmware and release notes](../downloads.en.md#mgkfb-bk7258) · [Guide](mgkfb-bk7258/README.en.md) |
| `espressif-esp-mosaico-v3` | Espressif ESP-Mosaico (ESP32-S31, 480×480 AMOLED, core board V1.2) | ESP32-S31 / ESP-IDF 6.1 | 16 MB Flash / 16 MB PSRAM | AEC, audio, display, touch, Wi-Fi | Not validated on hardware (3.0 basic sample) | Not released · [Guide](espressif-esp-mosaico-v3/README.md) |
| `luckfox-pico-ultra-w` | Luckfox Pico Ultra W (eMMC) | RV1106 / Buildroot Linux | 7.28 GiB eMMC / DDR unverified | 16 kHz audio, 720×720 touchscreen, MIS5001 camera, H.264, Wi-Fi | 3.0 bring-up, full system validation pending | [Official image](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing) · [Build from source](luckfox-pico-ultra-w/README.en.md#build-the-usb-kit) · [Flash and install](../../boards/luckfox/pico-ultra-w/flash.en.md) · [Board guide](luckfox-pico-ultra-w/README.en.md) |
| `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5 (chip rev3, 480×320 display) | ESP32-P4 / ESP-IDF 6.1 | 16 MB Flash / 32 MB PSRAM | AEC, audio, display, touch, H.264 camera, Wi-Fi (C6 coprocessor) | 3.0 basic build: boot, Wi-Fi, sign-in and binding retention validated on hardware; screen content, touch, sound and camera not yet validated | Not released · [Guide](waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md) |
| `lckfb-szpi-esp32s3` | LCKFB ESP32-S3 (PCB V1.0.1, 320×240 display) | ESP32-S3 / ESP-IDF 6.1 | 16 MB Flash / 8 MB PSRAM | Display, touch, button, Wi-Fi, audio (ES7210 + ES8311), camera (DVP MJPEG) | 3.0 basic build: boot, Wi-Fi, sign-in, binding retention and the move to dual app slots validated on hardware; screen content, touch, sound, camera and calls were validated only on earlier firmware ([#176](https://github.com/tangeai/xiaotai/issues/176)), not yet on the shared project | Not released · [Guide](lckfb-szpi-esp32s3/README.md) |
| `xmini-c3-v3` | Xmini-C3 V3 (128×64 monochrome OLED) | ESP32-C3 / ESP-IDF 6.1 | 16 MB Flash / no PSRAM | Monochrome display, button, audio (ES8311), Wi-Fi; T1, no camera, no touch | Not validated on hardware (3.0 basic, build only) | Not released · [Guide](xmini-c3-v3/README.md) |
| `waveshare-esp32-c6-touch-amoled-1-8-v2` | Waveshare ESP32-C6-Touch-AMOLED-1.8 (hardware V2, 368×448 portrait display) | ESP32-C6 / ESP-IDF 6.1.1 | 16 MB Flash / no PSRAM | Display, touch, button, audio (ES8311), Wi-Fi; T1, no camera | Not validated on hardware (3.0 basic, build only) | Not released · [Guide](waveshare-esp32-c6-touch-amoled-1-8-v2/README.md) |

## Renamed board IDs

Directory names and board IDs follow the vendor's official model name. A hardware revision stays in the name only when its pinout is incompatible with other revisions of the same model; otherwise it is recorded only in `revision` in `board.json`. Use this table to translate older documents, logs or build directories.

| Official model | Old ID | New ID | Old directory | New directory |
|---|---|---|---|---|
| ESP32-P4-WIFI6-Touch-LCD-3.5 | `waveshare-p4-rev3-v3` | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | `boards/waveshare/p4-rev3-v3` | `boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5` |
| LCKFB ESP32-S3 | `lckfb-szpi-esp32s3-v3` | `lckfb-szpi-esp32s3` | `boards/lckfb/szpi-esp32s3-v3` | `boards/lckfb/szpi-esp32s3` |
| Xmini-C3 V3 | `xmini-c3-v3-v3` | `xmini-c3-v3` | `boards/xmini/c3-v3-v3` | `boards/xmini/c3-v3` |

See release notes for downloads, feature scope, and known issues, and board guides for flashing, setup, and development. Hardware validation applies only to the recorded firmware and scope, not arbitrary source builds.

When adding a board, update the manifest, short board README, and full guide here. Photos must match the actual hardware revision; do not substitute another revision or display size.

TODO: Complete per-board validation dates, serial-log summaries, feature matrices, PCB and chip revisions, and Hardware IR tied to firmware SHA-256. This fills evidence gaps without changing the fact that the boards have previously run successfully.

All board guides follow [Documentation requirements](../../CONTRIBUTING.en.md#documentation-requirements), covering hardware, toolchain, development, building, flashing, testing, and troubleshooting.
