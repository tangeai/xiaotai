# Tange XiaoTai · Open-Source Cross-Chip AI Audio & Video Firmware

[Quick start](README.en.md) · [Architecture and development](ARCHITECTURE.en.md) · [Contributing](CONTRIBUTING.en.md) · [Documentation](docs/README.en.md)

[中文](README.md) · [English](README.en.md)

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE) [![Latest Stable](https://img.shields.io/badge/Stable-v2.1.6-brightgreen.svg)](docs/downloads.en.md) [![3.0 Pre-release](https://img.shields.io/badge/3.0%20Track-10%20Boards-orange.svg)](https://github.com/tangeai/xiaotai/releases)

**One MIT-licensed seven-layer firmware platform across the ESP32 family (S3 / P4 / C6 / C3 / S31), BK7258, and RV1106 Linux.** Flash from a desktop browser with no local toolchain to get **real-time AI chat, WeChat audio/video calls, browser live view & talkback, group intercom, and device-to-device calling**.

XiaoTai 3.0 separates **mechanism in the core framework** from **policy in the product**: `board.json` declares hardware facts while `product.json` defines product behavior, powering desktop companions, doorbells, care hubs, and headless voice devices on one codebase.

![XiaoTai overview: AI chat, WeChat calls, group intercom, and browser live audio/video](docs/images/xiaotai.gif)

▶ [Watch demo video on Bilibili (Chinese)](https://www.bilibili.com/video/BV1JpsP63EhY/) · **Fast path**: Pick a board → [flash firmware](#flash-the-firmware) → connect Wi-Fi → bind & talk.

### Start in 60 seconds

| Your goal | Recommended path | Jump right in |
|---|---|---|
| **I already have a board (3-min flash)** | Flash a stable release for daily use, or try a 3.0 pre-release candidate | [Firmware downloads (Stable + 3.0)](docs/downloads.en.md) · [Flashing steps](#flash-the-firmware) |
| **I am choosing hardware (10-board matrix)** | Compare chips, screens, touch, cameras, and validation scope | [Complete board catalog](docs/boards/README.en.md) · [3.0 Releases](https://github.com/tangeai/xiaotai/releases) |
| **I want to customize or port a board** | Explore the 7-layer framework, `product.json`, or upgrade from 2.x | [Architecture & development](ARCHITECTURE.en.md) · [2.x to 3.0 migration guide](docs/migration/2.x-to-3.0.en.md) |

### Release channels at a glance

| Channel | Current version | Coverage | Validation status & best fit |
|---|---|---|---|
| **Stable release** | `v2.1` line (latest `v2.1.6`) | 5 released boards | **Hardware verified** (per each board's release notes); best for ready-to-use flashing → [Downloads](docs/downloads.en.md) |
| **3.0 pre-release** | `v3.0.0-rc.*` (see Releases) | **All 10 boards** (ESP32 family + BK7258 + RV1106) | **Pending hardware validation** (isolated builds & host checks passed); best for 3.0 testing & development → [3.0 candidates](docs/downloads.en.md#30-pre-release-candidates-all-10-boards) |

**Online service**: Individuals can self-register and bind test devices at [xiaotai.chat](https://xiaotai.chat) with no current usage or duration cap. WeChat calling works through the Tange XiaoTai Mini Program with no extra credentials; custom model APIs and self-hosted backends are also supported.

## Choose a board and firmware

Match the exact hardware model and PCB (printed circuit board) revision; boards sharing a chip cannot blindly swap images.

The table highlights **5 boards with stable releases** and **1 Linux vision board**. For all **10 boards on the 3.0 track** (including ESP32-C6, ESP32-C3, ESP32-S31, and 3.5-inch P4), see the [complete board catalog](docs/boards/README.en.md).

| Board image | Model and board ID | Form factor & key features | Download & guide |
|---|---|---|---|
| <img src="docs/images/boards/lckfb-esp32s3.webp" alt="LCKFB ShiZhanPai ESP32-S3 board" width="180"> | LCKFB ShiZhanPai ESP32-S3<br>PCB V1.0.1 (2.x stable ID)<br>`lckfb-esp32s3` | 320×240 touchscreen<br>WeChat calls (device-to-phone video only), browser live view & talkback, AI chat | [Downloads](docs/downloads.en.md#lckfb-esp32s3)<br>[Flashing guide](docs/boards/lckfb-esp32s3/README.en.md#flashing) |
| <img src="docs/images/boards/lckfb-bk7258.webp" alt="LCKFB ShiZhanPai BK7258 board" width="180"> | LCKFB ShiZhanPai BK7258<br>BK7258 dual-core<br>`lckfb-bk7258` | Touchscreen + buttons<br>WeChat calls (device-to-phone video only), browser live view & talkback, AI chat, group intercom | [Downloads](docs/downloads.en.md#lckfb-bk7258)<br>[Flashing guide](docs/boards/lckfb-bk7258/README.en.md#flashing) |
| <img src="docs/images/boards/waveshare-esp32p4-touch-lcd-43c-v10.webp" alt="Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 board" width="180"> | Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3<br>PCB V1.0<br>`waveshare-esp32p4-touch-lcd-43c-v10` | 4.3" 800×480 touchscreen<br>Two-way WeChat audio/video calls, browser live view & talkback, AI chat | [Downloads](docs/downloads.en.md#waveshare-esp32p4-touch-lcd-43c-v10)<br>[Flashing guide](docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.en.md#flashing) |
| <img src="docs/images/boards/m5stack-cores3-lite.webp" alt="M5Stack CoreS3-Lite board" width="180"> | M5Stack CoreS3-Lite<br>K128-Lite · ILI9342C display<br>`m5stack-cores3-lite` | 320×240 touchscreen<br>WeChat calls (device-to-phone video only), browser live view & talkback, AI chat, group intercom | [Downloads](docs/downloads.en.md#m5stack-cores3-lite)<br>[Flashing guide](docs/boards/m5stack-cores3-lite/README.en.md#flashing) |
| <img src="docs/images/boards/mgkfb-bk7258.webp" alt="MGKFB BK7258 AI toy board with dual-eye displays" width="180"> | MGKFB BK7258 AI toy board<br>Dual-eye displays · 8 MiB Flash<br>`mgkfb-bk7258` | Dual-eye displays + physical buttons<br>WeChat calls (device-to-phone video only), browser live view & talkback, AI chat | [Downloads](docs/downloads.en.md#mgkfb-bk7258)<br>[Flashing guide](docs/boards/mgkfb-bk7258/README.en.md#flashing) |
| <img src="docs/images/boards/luckfox-pico-ultra-w.webp" alt="Luckfox Pico Ultra W board with touchscreen and camera" width="180"> | Luckfox Pico Ultra W<br>Rockchip RV1106 · Buildroot Linux<br>`luckfox-pico-ultra-w` | 720×720 touchscreen + MIS5001 camera<br>Two-way WeChat audio/video calls, browser live view & talkback, AI chat, group intercom | [Build from source](boards/luckfox/pico-ultra-w/download/README.md#build-from-source)<br>[Flashing guide](boards/luckfox/pico-ultra-w/flash.en.md) |

> **Selection & upgrade note**: LCKFB ShiZhanPai ESP32-S3 uses separate board IDs for the 2.x legacy project and the 3.0 shared project. Check the [complete board catalog](docs/boards/README.en.md) or the [2.x to 3.0 migration guide](docs/migration/2.x-to-3.0.en.md) before flashing or building.

Real device scenes:

<img src="docs/images/boards/example-av-1.webp" alt="Remote video during a WeChat video call" width="240"> <img src="docs/images/boards/example-av-2.webp" alt="WeChat voice call screen" width="240"> <img src="docs/images/boards/example-av-3.webp" alt="AI reply screen" width="240">

## Flash the firmware

Flashing tools and data-safety rules vary by chip family. Confirm whether you want a **2.x stable release** or a **3.0 pre-release candidate**, and review the safety notes on the [firmware downloads page](docs/downloads.en.md) first.

1. **Pick the target image.** Get the stable image for your board on [Firmware downloads](docs/downloads.en.md), or download a 3.0 candidate package and `SHA256SUMS.txt` from [GitHub Releases](https://github.com/tangeai/xiaotai/releases).
2. **Connect and back up.** Use a data-capable USB cable and close serial monitors. Open the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) in desktop Chrome or Edge: pick **Espressif (ESP32 family)** for ESP32 boards or **Beken (BK7258)** for BK7258. Back up BK7258 factory RF calibration data before a first flash, and never run a full-chip erase.
3. **Write using the platform rules.** Select **Xiaotai firmware** when the online catalog lists your stable build; otherwise switch to **Local BIN** and verify the offset before flashing.
   - **ESP32-S3 / P4 / C6 / C3 full images**: Use `_merged.bin` at `0x0`. This overwrites Wi-Fi and binding data in NVS. On Waveshare P4 4.3-inch, never power off during the first-boot C6 co-processor update.
   - **ESP32-S31**: **Never flash a full image at `0x0` or erase the chip.** Follow the [downloads safety notes](docs/downloads.en.md#flashing-safety-notes) to write the app slot only or install via Vibe Mode.
   - **BK7258**: Use `_all-app.bin` at `0x0` while preserving factory calibration partitions.
   - **RV1106 Linux**: Follow the [Luckfox flashing guide](boards/luckfox/pico-ultra-w/flash.en.md) via Windows ADB; do not use the web flasher.

![Local BIN in the production web flasher showing the full image start address 0x0](docs/images/flashing/web-flasher-local-bin.en.png)

The screenshot shows an ESP32 full-image flash as an example. Find images and checksums on [Firmware downloads](docs/downloads.en.md).

## First use

1. **Configure Wi-Fi**: After reboot, join the open `XiaoTai-XXXX` hotspot ("no internet" is expected). Open `http://192.168.6.1` if the portal does not pop up, then submit your 2.4 GHz Wi-Fi credentials.
2. **Bind the device**: Reconnect your phone to the internet, open the [XiaoTai devices page](https://xiaotai.chat/devices), and scan the QR code or enter the six-digit code (preserving leading zeros) shown or spoken by the device.
3. **Start chatting and calling**:
   - Start **AI chat** on the device, or open **browser live view & talkback** from the devices page.
   - Authorize WeChat contacts in the Tange XiaoTai Mini Program to place and receive WeChat calls. In the 3.0 default `companion` policy, quick-call keys place a **WeChat voice call** first; touchscreens let you choose voice or video on the contact details screen, and video mismatches fall back to audio. Check your board guide for one-way vs. two-way video support.
4. **Reset and troubleshoot**: To switch Wi-Fi or rebind, use the on-device reset flow (or your board's button/serial reset) instead of a full-chip erase. Check the [troubleshooting index](docs/README.en.md#troubleshooting-and-serial-diagnostics) first, and include board ID, firmware version, media direction, and redacted serial logs when reporting issues.

## Build from source

No local toolchain is needed to flash prebuilt releases. To customize XiaoTai 3.0 or build from source, clone the repository and inspect the board registry:

```bash
git clone https://github.com/tangeai/xiaotai.git
cd xiaotai
python3 tools/build.py --list-boards
python3 tools/build.py --validate
```

All platforms build through `tools/build.py`. The 3.0 ESP32 shared app omits prebuilt TiRTC libraries by default; fetch the official library once if you need real-time AI chat, calls, and live view (example using the 3.0 `m5stack-cores3-lite` board):

```bash
python3 tools/tirtc_sources.py fetch esp32s3-idf6.1
. tools/activate_esp_idf.sh
python3 tools/build.py --board m5stack-cores3-lite --out output/m5 --dry-run
python3 tools/build.py --board m5stack-cores3-lite --out output/m5
```

> **Important**: `lckfb-esp32s3` in the table above points to the **2.x legacy project** for LCKFB ShiZhanPai ESP32-S3. To build that hardware on the 3.0 shared project, look up its 3.0 board ID in the [complete board catalog](docs/boards/README.en.md) or [2.x to 3.0 migration guide](docs/migration/2.x-to-3.0.en.md#complete-board-id-and-project-mapping). `--out` applies to ESP-IDF shared-app boards only; pass `--product <product-id>` (`companion`, `doorbell`, `elderly-care`, or `voice-companion`) on ESP-IDF or BK7258, and omit `--product` for `luckfox-pico-ultra-w`.

Pinned SDKs and toolchains across platforms (see the [complete board catalog](docs/boards/README.en.md) for per-board dependencies):

| Platform | Target chips | SDK & pinned commit | Compiler |
|---|---|---|---|
| ESP-IDF shared app | ESP32-S3 / P4 / C6 / C3 / S31 | Espressif ESP-IDF v6.1.1 ([`051e4c4`](https://github.com/espressif/esp-idf/commit/051e4c4eb20346e043cdd47bc388fde75ff8af63)) | `xtensa-esp-elf-gcc 15.2.0` / `riscv32-esp-elf-gcc 15.2.0` |
| Beken shared app | BK7258 | Beken BK-AVDK SMP `release/v3.1.1.10` ([`398cab2`](https://github.com/bekencorp/bk_avdk_smp/commit/398cab28b938e69ba2071a597daf00845dd080b6)) | `arm-none-eabi-gcc 10.3.1` (`10.3-2021.10`) |
| Linux app | RV1106 | Buildroot 250607 base image | Luckfox RV1106 cross toolchain (see board guide) |

Before building any ESP32 board, run `. tools/activate_esp_idf.sh` from the repository root and verify `idf.py --version`. See [Contributing](CONTRIBUTING.en.md) for host tests, boundary gates, and release rules.

## Get involved and related repositories

Pick the path that fits you best:

- **Try it and share**: Post photos, setup questions, or new-board ideas in [GitHub Discussions](https://github.com/tangeai/xiaotai/discussions).
- **Non-code contributions**: Share redacted serial logs, PCB-accurate board photos, flashing fixes, or Chinese/English doc improvements.
- **Code and board ports**: Explore [`good first issue`](https://github.com/tangeai/xiaotai/labels/good%20first%20issue) or follow [Adding a board](CONTRIBUTING.en.md#adding-a-board). Follow the [Code of Conduct](CODE_OF_CONDUCT.md#english) and report security vulnerabilities privately per the [Security Policy](SECURITY.md#english).

This repository (`tangeai/xiaotai`) hosts both the 2.x stable releases and the 3.0 cross-chip platform. Other hardware lines live in:

- XiaoTai ESP32 standalone line: [tangeai/xiaotai-esp32](https://github.com/tangeai/xiaotai-esp32)
- XiaoTai Lierda: [tangeai/xiaotai-lierda](https://github.com/tangeai/xiaotai-lierda)

## Next steps

- **Browse by role**: Open the [Documentation hub](docs/README.en.md) for Quick Start, Troubleshooting, Products, Architecture/Porting, and Contributing.
- **Upgrade from 2.x to 3.0**: Read the [2.x to 3.0 migration guide](docs/migration/2.x-to-3.0.en.md) for board ID mappings, partition safety, and rollback steps.
- **Explore architecture & policies**: Read [Architecture and development](ARCHITECTURE.en.md), [Product manifests](products/README.md) (Chinese), and the [architecture PRD v2.1](docs/framework/architecture/prd-framework-architecture.md) (Chinese).

This repository's own code and documentation are licensed under the [MIT License](LICENSE). Third-party dependencies and assets are tracked in [Third-party assets](THIRD_PARTY.en.md).
