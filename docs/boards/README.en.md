# Supported Boards

[中文](README.md) · [English](README.en.md)

Check the board model and PCB revision. For ESP32 and BK7258 boards, choose matching firmware from [Downloads](../downloads.en.md). For the Luckfox Pico Ultra W, flash the Luckfox Buildroot system and install the RV1106 application separately.

MCU board IDs come from `boards/*/*/board.json` and identify boards in builds, packages, and logs. Boards with the same chip can require different images. The RV1106 application has its own build instructions.

AEC means acoustic echo cancellation. Flash is nonvolatile storage; PSRAM provides large runtime buffers for media.

[Firmware downloads](../downloads.en.md) lists current MCU board releases. Board guides identify supported hardware, then explain flashing tools, flashing steps, and first use, followed by split-file flashing, source builds, and hardware parameters.

USB ports, download mode, flash addresses, and image counts are board-specific.

| Board ID | Vendor and model | Platform | Resources | Features | Hardware record | Links |
|---|---|---|---|---|---|---|
| `lckfb-esp32s3` | LCKFB ESP32-S3 (ESP32-S3-WROOM-1-N16R8, PCB V1.0.1) | ESP32-S3 / ESP-IDF 5.5.5 | 16 MB Flash / 8 MB PSRAM | AEC, audio, display, touch, camera, Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#lckfb-esp32s3) · [Guide](lckfb-esp32s3/README.en.md) |
| `waveshare-esp32p4-touch-lcd-43c-v10` | Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 | ESP32-P4 / ESP-IDF 5.5.5 | 32 MB Flash / 32 MB PSRAM | AEC, audio, display, touch, camera, Hosted Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#waveshare-esp32p4-touch-lcd-43c-v10) · [Guide](waveshare-esp32p4-touch-lcd-43c-v10/README.en.md) |
| `lckfb-bk7258` | LCKFB BK7258 | BK7258 / Beken AVDK | 8 MiB Flash / 16 MiB PSRAM / 640 KiB SRAM (build configuration) | Audio, display, touch, H.264 camera, Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#lckfb-bk7258) · [Guide](lckfb-bk7258/README.en.md) |
| `m5stack-cores3-lite` | M5Stack CoreS3-Lite (K128-Lite) | ESP32-S3 / ESP-IDF 5.5.5 | 16 MB Flash / 8 MB PSRAM | AEC, audio, touchscreen, GC0308, Wi-Fi | Hardware validation recorded | [Firmware and release notes](../downloads.en.md#m5stack-cores3-lite) · [Guide](m5stack-cores3-lite/README.en.md) |
| `mgkfb-bk7258` | MGKFB AI Toy Development Board BK7258 (PCB revision unconfirmed) | BK7258 / AVDK SMP | 8 MiB Flash (user-confirmed) / PSRAM capacity pending measurement | Dual eye displays, buttons, audio, H.264 camera, Wi-Fi | Dual eye displays validated on hardware | [Firmware and release notes](../downloads.en.md#mgkfb-bk7258) · [Guide](mgkfb-bk7258/README.en.md) |
| — | Luckfox Pico Ultra W | Rockchip (RK) RV1106 / Buildroot Linux | eMMC | Wi-Fi, 720×720 touchscreen, MIS5001 camera, AI chat, WeChat audio/video calls, group intercom | [Capabilities and limitations](../../apps/rv1106/docs/features.md) | [Source](../../apps/rv1106/README.md) · [Build the app](../../apps/rv1106/docs/build.md) · [First-time flashing](../../apps/rv1106/docs/flash.md) · [Application updates](../../apps/rv1106/docs/deploy.md) (Chinese guides) |

See release notes for downloads, feature scope, and known issues, and board guides for flashing, setup, and development. Hardware validation applies only to the recorded firmware and scope, not arbitrary source builds.

When adding an MCU board, update the manifest, short board README, and full guide here. Photos must match the actual hardware revision; do not substitute another revision or display size.

TODO: Complete per-board validation dates, serial-log summaries, feature matrices, PCB and chip revisions, and Hardware IR tied to firmware SHA-256. This fills evidence gaps without changing the fact that the boards have previously run successfully.

All board guides follow [Documentation requirements](../../CONTRIBUTING.en.md#documentation-requirements), covering hardware, toolchain, development, building, flashing, testing, and troubleshooting.
