# Supported Boards

[中文](README.md) · [English](README.en.md)

Check the physical model, choose matching firmware from [Downloads](../downloads.en.md), and follow that board's flashing guide.

This page follows `boards/*/*/board.json`. Board IDs are permanent identities in builds, packages, and logs. Check the full model and PCB revision; firmware for the same chip is not necessarily interchangeable.

AEC means acoustic echo cancellation. Flash is nonvolatile storage; PSRAM provides large runtime buffers for media.

[Firmware downloads](../downloads.en.md) maintains current releases. Board guides identify supported hardware, then explain flashing tools, flashing steps, and first use, followed by split-file flashing, source builds, and hardware parameters.

USB ports, download mode, flash addresses, and image counts are board-specific.

| Board ID | Vendor and model | Platform | Resources | Features | Hardware record | Links |
|---|---|---|---|---|---|---|
| `lckfb-esp32s3` | LCKFB ESP32-S3 (ESP32-S3-WROOM-1-N16R8, PCB V1.0.1) | ESP32-S3 / ESP-IDF 6.1.1 | 16 MB Flash / 8 MB PSRAM | AEC, audio, display, touch, camera, Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#lckfb-esp32s3) · [Guide](lckfb-esp32s3/README.en.md) |
| `waveshare-esp32p4-touch-lcd-43c-v10` | Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 | ESP32-P4 / ESP-IDF 6.1.1 | 32 MB Flash / 32 MB PSRAM | AEC, audio, display, touch, camera, Hosted Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#waveshare-esp32p4-touch-lcd-43c-v10) · [Guide](waveshare-esp32p4-touch-lcd-43c-v10/README.en.md) |
| `lckfb-bk7258` | LCKFB BK7258 | BK7258 / Beken AVDK | 8 MiB Flash / 16 MiB PSRAM / 640 KiB SRAM (build configuration) | Audio, display, touch, H.264 camera, Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#lckfb-bk7258) · [Guide](lckfb-bk7258/README.en.md) |
| `m5stack-cores3-lite` | M5Stack CoreS3-Lite (K128-Lite) | ESP32-S3 / ESP-IDF 6.1.1 | 16 MB Flash / 8 MB PSRAM | AEC, audio, touchscreen, GC0308, Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#m5stack-cores3-lite) · [Guide](m5stack-cores3-lite/README.en.md) |
| `mgkfb-bk7258` | MGKFB AI Toy Development Board BK7258 (PCB revision unconfirmed) | BK7258 / AVDK SMP | 8 MiB Flash (user-confirmed) / PSRAM capacity pending measurement | Dual eye displays, buttons, audio, H.264 camera, Wi-Fi | Dual eye displays validated on hardware | [Firmware and release notes](../downloads.en.md#mgkfb-bk7258) · [Guide](mgkfb-bk7258/README.en.md) |

See release notes for downloads, feature scope, and known issues, and board guides for flashing, setup, and development. Hardware validation applies only to the recorded firmware and scope, not arbitrary source builds.

<a id="xiaotai-esp32-boards"></a>

## Boards supported by the XiaoTai ESP32 repository

Firmware and source for the three boards below live in the [XiaoTai ESP32 repository](https://github.com/tangeai/xiaotai-esp32) (`tangeai/xiaotai-esp32`), not in this repository's board manifests.

Download firmware from its [Releases](https://github.com/tangeai/xiaotai-esp32/releases/latest): pick the complete image whose file name contains the firmware keyword. It ends in `_merged.bin`, is written from `0x0`, and overwrites the saved Wi-Fi and binding information.

Flashing, network setup, features, and building are described on each board page (in Chinese).

| Vendor and model | Chip | Display and camera | Main features | Firmware keyword | Board page |
|---|---|---|---|---|---|
| GUITION JC1060F570C (module ESP32-S31-WROOM-3-N16R16V) | ESP32-S31 | 7-inch 1024×600 touchscreen, no camera | AI chat, device intercom, WeChat voice calls, group talk, live view (audio), door entry | `guition-esp32s31` | [GUITION JC1060F570C](https://github.com/tangeai/xiaotai-esp32/blob/main/docs/开发板/GUITION-JC1060F570C.md) (Chinese) |
| Wireless-Tag WT99P461-S1 (hardware revision 1V1) | ESP32-P4, Wi-Fi from an ESP32-C61 | 1024×600 touchscreen, camera | Door entry, AI chat, AI vision, device intercom, WeChat voice and video calls, group talk, live view | `qiming-esp32p4` | [WT99P461-S1](https://github.com/tangeai/xiaotai-esp32/blob/main/docs/开发板/WT99P461-S1.md) (Chinese) |
| Xmini C3 (hardware revision V3) | ESP32-C3 | 128×64 monochrome display, one button, no camera | AI chat, device intercom, WeChat voice calls, group talk, live view (audio), doorbell outdoor unit | `xmini-esp32c3` | [Xmini C3](https://github.com/tangeai/xiaotai-esp32/blob/main/docs/开发板/Xmini-C3.md) (Chinese) |

When adding a board, update the manifest, short board README, and full guide here. Photos must match the actual hardware revision; do not substitute another revision or display size.

TODO: Complete per-board validation dates, serial-log summaries, feature matrices, PCB and chip revisions, and Hardware IR tied to firmware SHA-256. This fills evidence gaps without changing the fact that the boards have previously run successfully.

All board guides follow [Documentation requirements](../../CONTRIBUTING.en.md#documentation-requirements), covering hardware, toolchain, development, building, flashing, testing, and troubleshooting.
