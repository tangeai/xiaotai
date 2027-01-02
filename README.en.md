# Tange XiaoTai · Open-Source Cross-Chip AI Audio & Video Firmware

[Quick start](README.en.md) · [Architecture and development](ARCHITECTURE.en.md) · [Contributing](CONTRIBUTING.en.md) · [Documentation](docs/README.en.md)

[中文](README.md) · [English](README.en.md)

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE) [![v3.0.1](https://img.shields.io/badge/Release-v3.0.1-brightgreen.svg)](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) [![v2.1.6](https://img.shields.io/badge/2.x-v2.1.6-blue.svg)](docs/downloads.en.md)

**One MIT-licensed seven-layer firmware platform across the ESP32 family (S3 / P4 / C6 / C3 / S31), BK7258, and RV1106 Linux.**

Supports **real-time AI chat, WeChat audio/video calls, browser live view & talkback, group intercom, and device-to-device calling**, pruned by board hardware, network link, and build configuration; flashing methods vary by chip family.

XiaoTai 3.0 separates **mechanism in the core framework** from **policy in the product**: `board.json` declares hardware facts while `product.json` defines product behavior, powering XiaoTai, doorbells, care hubs, and headless voice terminals on one codebase.

![XiaoTai overview: AI chat, WeChat calls, group intercom, and browser live audio/video](docs/images/xiaotai.gif)

▶ [Watch demo video on Bilibili (Chinese)](https://www.bilibili.com/video/BV1JpsP63EhY/) · **Fast path**: Pick a board → [flash firmware](#flash-the-firmware) → connect Wi-Fi → bind & talk.

### Start in 60 seconds

| Your goal | Recommended path | Jump right in |
|---|---|---|
| **I already have a board (quick flash)** | `v3.0.1` release covers all 10 boards; use `v2.1` for 2.x hardware-verified maintenance builds | [v3.0.1 Release](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) · [Firmware downloads](docs/downloads.en.md) · [Flashing steps](#flash-the-firmware) |
| **I am choosing hardware (10-board matrix)** | Compare chips, displays, touch, cameras, validation scope, and flashing tools | [Complete board catalog](docs/boards/README.en.md) · [v3.0.1 Release](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) |
| **I want to customize or port a board** | Explore the 7-layer framework, `product.json`, or upgrade from 2.x | [Architecture & development](ARCHITECTURE.en.md) · [2.x to 3.0 migration guide](docs/migration/2.x-to-3.0.en.md) |

### Release channels at a glance

| Channel | Current version | Coverage | Validation status & best fit |
|---|---|---|---|
| **3.0 release (Latest)** | [`v3.0.1`](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) (`3.0.1+build.1000`) | **All 10 registered boards** (ESP32 family + BK7258 + RV1106) | **Compiled; host & CI verified** (all 10 boards / 12 assets passed identity & SHA-256 checks; Waveshare ESP32-P4 4.3C and LCKFB ESP32-S3 **hardware verified** on 3 devices covering 2 board models, remaining 8 boards **pending hardware validation**; see release notes for scope) → [v3.0.1 Release](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) · [v3.0.1_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_SHA256SUMS.txt) |
| **2.x stable maintenance** | `v2.1` line (latest `v2.1.6`) | 5 released 2.x boards | **Hardware verified** (per each board's release notes); best for ready-to-use 2.x maintenance → [2.x Downloads](docs/downloads.en.md#stable-releases-v21-line) |

**Online service**: Individuals can self-register and bind test devices at [xiaotai.chat](https://xiaotai.chat) with no current usage or duration cap. WeChat calling works through the Tange XiaoTai Mini Program with no extra credentials; custom model APIs and self-hosted backends are also supported.

## Choose a board and firmware

Match the exact hardware model and PCB (printed circuit board) revision; boards sharing a chip cannot swap images.

The table lists **all 10 boards in the v3.0.1 release**. See the [v3.0.1 Release page](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) for full notes and the [complete board catalog](docs/boards/README.en.md) for specs and validation details.

| Board image | Model and 3.0 board ID | Form factor & key features (pruned by hardware/build) | Download & guide |
|---|---|---|---|
| <img src="docs/images/boards/lckfb-esp32s3.webp" alt="LCKFB ShiZhanPai ESP32-S3 board" width="180"> | LCKFB ShiZhanPai ESP32-S3<br>PCB V1.0.1 · ESP32-S3<br>`lckfb-szpi-esp32s3` | 320×240 touchscreen + camera<br>AI chat, WeChat calls, browser live view & talkback, group intercom | [v3.0.1_lckfb-szpi-esp32s3_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_lckfb-szpi-esp32s3_merged.bin)<br>[Flashing guide](docs/boards/lckfb-szpi-esp32s3/README.en.md#flashing) |
| <img src="docs/images/boards/m5stack-cores3-lite.webp" alt="M5Stack CoreS3-Lite board" width="180"> | M5Stack CoreS3-Lite<br>K128-Lite · ESP32-S3<br>`m5stack-cores3-lite` | 320×240 touchscreen + camera<br>AI chat, WeChat calls, browser live view & talkback, group intercom | [v3.0.1_m5stack-cores3-lite_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_m5stack-cores3-lite_merged.bin)<br>[Flashing guide](docs/boards/m5stack-cores3-lite/README.en.md#flashing) |
| <img src="docs/images/boards/waveshare-esp32p4-touch-lcd-43c-v10.webp" alt="Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 board" width="180"> | Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3<br>PCB V1.0 · ESP32-P4<br>`waveshare-esp32p4-touch-lcd-43c-v10` | 4.3" 800×480 touchscreen + camera<br>Two-way audio/video calls, browser live view & talkback, AI chat, group intercom | [v3.0.1_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin)<br>[Flashing guide](docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.en.md#flashing) |
| <img src="docs/images/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5.webp" alt="Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5 board" width="180"> | Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5<br>rev3 · ESP32-P4<br>`waveshare-esp32-p4-wifi6-touch-lcd-3-5` | 3.5" 480×320 touchscreen + camera<br>Two-way audio/video calls, browser live view & talkback, AI chat, group intercom | [v3.0.1_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin)<br>[Flashing guide](docs/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.en.md#flashing) |
| <img src="docs/images/boards/waveshare-esp32-c6-touch-amoled-1-8-v2.webp" alt="Waveshare ESP32-C6-Touch-AMOLED-1.8 V2 board" width="180"> | Waveshare ESP32-C6-Touch-AMOLED-1.8 V2<br>HW V2 · ESP32-C6<br>`waveshare-esp32-c6-touch-amoled-1-8-v2` | 1.8" AMOLED touchscreen (no camera, no PSRAM)<br>T1 lightweight profile: provisioning, binding & touch UI (no live view) | [v3.0.1_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin)<br>[Flashing guide](docs/boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.en.md#flashing) |
| <img src="docs/images/boards/xmini-c3-v3.webp" alt="Xmini-C3 V3 board" width="180"> | Xmini-C3 V3<br>V3 wiring · ESP32-C3<br>`xmini-c3-v3` | 128×64 monochrome OLED + 1 button (no camera/touch)<br>T1 baseline: single-key & status display (no live view) | [v3.0.1_xmini-c3-v3_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_xmini-c3-v3_merged.bin)<br>[Flashing guide](docs/boards/xmini-c3-v3/README.en.md#flashing) |
| <img src="docs/images/boards/espressif-esp-mosaico-v3.webp" alt="Espressif ESP-Mosaico ESP32-S31 board" width="180"> | Espressif ESP-Mosaico<br>V1.0 / V1.2 · ESP32-S31<br>`espressif-esp-mosaico-v3` | 480×480 AMOLED touchscreen + 1 button (no camera)<br>AI chat, WeChat/device calls (one-way receive video), group intercom | [v3.0.1_espressif-esp-mosaico-v3_app.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_espressif-esp-mosaico-v3_app.bin) · [v3.0.1_espressif-esp-mosaico-v3.irisfw](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_espressif-esp-mosaico-v3.irisfw)<br>[Flashing guide](docs/boards/espressif-esp-mosaico-v3/README.en.md#flashing) |
| <img src="docs/images/boards/lckfb-bk7258.webp" alt="LCKFB ShiZhanPai BK7258 board" width="180"> | LCKFB ShiZhanPai BK7258<br>BK7258 dual-core<br>`lckfb-bk7258` | Touchscreen + buttons + camera<br>AI chat, WeChat calls, browser live view & talkback, group intercom | [v3.0.1_lckfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_lckfb-bk7258_all-app.bin)<br>[Flashing guide](docs/boards/lckfb-bk7258/README.en.md#flashing) |
| <img src="docs/images/boards/mgkfb-bk7258.webp" alt="MGKFB BK7258 AI toy board with dual-eye displays" width="180"> | MGKFB BK7258 AI toy board<br>Dual-eye displays · 8 MiB Flash<br>`mgkfb-bk7258` | Dual-eye displays + physical buttons + optional camera<br>AI chat, WeChat calls, group intercom (web-managed), browser live view & talkback (with camera) | [v3.0.1_mgkfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_mgkfb-bk7258_all-app.bin)<br>[Flashing guide](docs/boards/mgkfb-bk7258/README.en.md#flashing) |
| <img src="docs/images/boards/luckfox-pico-ultra-w.webp" alt="Luckfox Pico Ultra W board with touchscreen and camera" width="180"> | Luckfox Pico Ultra W<br>Rockchip RV1106 · Buildroot Linux<br>`luckfox-pico-ultra-w` | 720×720 touchscreen + MIS5001 camera<br>Two-way WeChat audio/video calls, browser live view & talkback, AI chat, group intercom | [v3.0.1 Release](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) · [Build from source](boards/luckfox/pico-ultra-w/download/README.md#build-from-source)<br>[Flashing guide](boards/luckfox/pico-ultra-w/flash.en.md) |

> **Luckfox first-install bundle**: Eligible `luckfox-pico-ultra-w` boards can fetch [v3.0.1_luckfox-pico-ultra-w_usb.zip](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_luckfox-pico-ultra-w_usb.zip) (3,746,400 B) for Windows ADB first installation only.
>
> **Checksum manifest**: Verify every downloaded `v3.0.1` asset against [v3.0.1_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_SHA256SUMS.txt) (1,178 B, SHA-256 `787106db047c971103f4f2ffc097126c143979b84d075f7b77cadfea66034884`).

### 2.x stable maintenance (5 released boards)

For ready-to-use `v2.1` stable releases, see [Firmware downloads](docs/downloads.en.md#stable-releases-v21-line). LCKFB ShiZhanPai ESP32-S3 uses the legacy ID `lckfb-esp32s3` for 2.x (vs `lckfb-szpi-esp32s3` on 3.0); review the [2.x to 3.0 migration guide](docs/migration/2.x-to-3.0.en.md) before switching tracks.

| Model and 2.x board ID | Key 2.x stable features | 2.x download & guide |
|---|---|---|
| LCKFB ShiZhanPai ESP32-S3 (PCB V1.0.1)<br>`lckfb-esp32s3` | 320×240 touchscreen<br>WeChat calls (device-to-phone video only), browser live view & talkback, AI chat | [Downloads](docs/downloads.en.md#lckfb-esp32s3)<br>[Flashing guide](docs/boards/lckfb-esp32s3/README.en.md#flashing) |
| LCKFB ShiZhanPai BK7258<br>`lckfb-bk7258` | Touchscreen + buttons<br>WeChat calls (device-to-phone video only), browser live view & talkback, AI chat, group intercom | [Downloads](docs/downloads.en.md#lckfb-bk7258)<br>[Flashing guide](docs/boards/lckfb-bk7258/README.en.md#flashing) |
| Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (PCB V1.0)<br>`waveshare-esp32p4-touch-lcd-43c-v10` | 4.3" 800×480 touchscreen<br>Two-way WeChat audio/video calls, browser live view & talkback, AI chat | [Downloads](docs/downloads.en.md#waveshare-esp32p4-touch-lcd-43c-v10)<br>[Flashing guide](docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.en.md#flashing) |
| M5Stack CoreS3-Lite (K128-Lite · ILI9342C)<br>`m5stack-cores3-lite` | 320×240 touchscreen<br>WeChat calls (device-to-phone video only), browser live view & talkback, AI chat, group intercom | [Downloads](docs/downloads.en.md#m5stack-cores3-lite)<br>[Flashing guide](docs/boards/m5stack-cores3-lite/README.en.md#flashing) |
| MGKFB BK7258 AI toy board (8 MiB Flash)<br>`mgkfb-bk7258` | Dual-eye displays + physical buttons<br>WeChat calls (device-to-phone video only), browser live view & talkback, AI chat | [Downloads](docs/downloads.en.md#mgkfb-bk7258)<br>[Flashing guide](docs/boards/mgkfb-bk7258/README.en.md#flashing) |

Real device scenes:

<img src="docs/images/boards/example-av-1.webp" alt="Remote video during a WeChat video call" width="240"> <img src="docs/images/boards/example-av-2.webp" alt="WeChat voice call screen" width="240"> <img src="docs/images/boards/example-av-3.webp" alt="AI reply screen" width="240">

## Flash the firmware

Flashing tools and data-safety rules vary by chip family. Confirm whether you want the **`v3.0.1` release** or a **2.x maintenance release**, and review the [flashing safety notes](docs/downloads.en.md#flashing-safety-notes) first.

1. **Fetch and verify.** Download `v3.0.1` assets from the board table above or the [v3.0.1 Release page](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1), and verify SHA-256 with [v3.0.1_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_SHA256SUMS.txt) (`shasum -a 256 -c v3.0.1_SHA256SUMS.txt`); fetch 2.x maintenance builds from [Firmware downloads](docs/downloads.en.md#stable-releases-v21-line).
2. **Connect and back up.** Use a data-capable USB cable and close serial monitors. Follow your chip family's backup rules and never run a blind full-chip erase.
3. **Write using the platform rules.**
   - **ESP32-S3 / P4 / C6 / C3 full images**: Use the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) (desktop Chrome/Edge, **Espressif** → **Local BIN**) or `esptool` to flash `_merged.bin` at `0x0`. This overwrites NVS Wi-Fi and binding data; on Waveshare P4 4.3-inch, never power off during the first-boot C6 update.
   - **ESP32-S31 (`espressif-esp-mosaico-v3`)**: **Never flash a full image at `0x0` or erase the chip.** Preserve the first 2 MiB factory system; write `main_app` only at `0x210000` (`_app.bin`) or install `.irisfw` via Vibe Mode (≥0.2.0).
   - **BK7258**: For initial flashing, use **BKFIL** and back up factory RF calibration data first (never full-chip erase), writing `_all-app.bin` at `0x0`; supported stable builds can also use the Web Flasher (**Beken**).
   - **RV1106 Linux (`luckfox-pico-ultra-w`)**: Follow the [Luckfox flashing guide](boards/luckfox/pico-ultra-w/flash.en.md) for initial **Windows ADB** install on stock Buildroot 250607 (`install.cmd check` first); update existing installs with a full `.tar` and never use the web flasher.

![Local BIN in the production web flasher showing the full image start address 0x0](docs/images/flashing/web-flasher-local-bin.en.png)

The screenshot shows an ESP32 full-image flash as an example. Find images and checksums on the [v3.0.1 Release page](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) and [Firmware downloads](docs/downloads.en.md).

## First use

1. **Connect Wi-Fi**:
   - **Boards with AP portal enabled (default)**: On first boot without Wi-Fi, join the open `XiaoTai-XXXX` hotspot ("no internet" is expected; no provisioning QR code is displayed). When the hotspot is ready and local prompt audio is available, the XiaoTai default policy plays the voice prompt "已进入配网模式，请连接小钛热点" (entered provisioning mode, please connect to the XiaoTai hotspot). Submit your 2.4 GHz Wi-Fi credentials in the captive portal, or open `http://192.168.6.1` if it does not pop up automatically.
   - **Board exceptions**: `espressif-esp-mosaico-v3` (ESP32-S31) disables the AP portal and serial provisioning by default, using saved NVS Wi-Fi or read-only Vibe Mode `sysmeta` fallback; `luckfox-pico-ultra-w` (RV1106) selects Wi-Fi directly on screen.
2. **Bind the device**: Once the device is online, reconnect your phone to the internet, open the [XiaoTai devices page](https://xiaotai.chat/devices), and scan the device binding QR code (distinct from the WeChat contact authorization QR code) or enter the six-digit code (preserving leading zeros). Screenless boards announce the code by voice without requiring a screen.
3. **Start chatting and calling**:
   - Start **AI chat** on voice-capable boards, or open **browser live view & talkback** on camera-equipped boards. Pruning `live_view` on camera-less boards does not prevent one-way receive-only video during calls.
   - Authorize WeChat contacts in the Tange XiaoTai Mini Program to place WeChat or device-to-device calls. In the 3.0 XiaoTai default policy (`companion`), quick-call keys place a **WeChat voice call** first; touchscreens choose voice or video on the contact details screen. Calls negotiate audio-only, one-way video, or two-way video from both peers' send/receive capabilities and fall back to audio per policy.
4. **Switch Wi-Fi, reset, and troubleshoot**:
   - To switch Wi-Fi while preserving device identity and binding, choose **Re-provision Wi-Fi** (重新配网) in device settings.
   - Choose **Reset device** (重置设备) only when you intend to clear device identity, Wi-Fi credentials, and local settings; on screenless or button boards, follow your [board guide](docs/boards/README.en.md) rather than erasing the full flash.
   - Check the [troubleshooting index](docs/README.en.md#troubleshooting-and-serial-diagnostics) first, and include board ID, firmware version, media direction, and redacted serial logs when reporting issues.

## Build from source

No local toolchain is needed to flash prebuilt releases. To reproduce `v3.0.1` or customize XiaoTai 3.0 from source, clone the repository, check out `v3.0.1`, and inspect the board registry:

```bash
git clone https://github.com/tangeai/xiaotai.git
cd xiaotai
git checkout v3.0.1
python3 tools/build.py --list-boards
python3 tools/build.py --validate
```

Before your first ESP32 build, install pinned ESP-IDF v6.1.1: on Linux/macOS run `bash tools/setup_esp_idf.sh esp32s3` (accepts `esp32s3`, `esp32p4`, or `all`), or install ESP-IDF v6.1.1 via Espressif Installation Manager (EIM) on Windows and other ESP32 targets.

All platforms build through `tools/build.py`. The 3.0 ESP32 shared app omits prebuilt TiRTC libraries by default; fetch the official library once if you need real-time AI chat, calls, and live view (example using the 3.0 `m5stack-cores3-lite` board):

```bash
bash tools/setup_esp_idf.sh esp32s3   # First-time ESP-IDF v6.1.1 setup; skip if already installed or using EIM
python3 tools/tirtc_sources.py fetch esp32s3-idf6.1
. tools/activate_esp_idf.sh
python3 tools/build.py --board m5stack-cores3-lite --out output/m5 --dry-run
python3 tools/build.py --board m5stack-cores3-lite --out output/m5
```

> **Important**: For LCKFB ShiZhanPai ESP32-S3, use `lckfb-szpi-esp32s3` on the 3.0 shared project (`lckfb-esp32s3` is the 2.x legacy project only; see the [2.x to 3.0 migration guide](docs/migration/2.x-to-3.0.en.md#complete-board-id-and-project-mapping)). `--out` applies to ESP-IDF shared-app boards only; pass `--product <product-id>` (`companion`, `doorbell`, `elderly-care`, or `voice-companion`) on ESP-IDF or BK7258, and omit `--product` for `luckfox-pico-ultra-w`.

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

This repository (`tangeai/xiaotai`) hosts both the 3.0 cross-chip platform and the 2.x stable maintenance releases. Other hardware lines live in:

- XiaoTai ESP32 standalone line: [tangeai/xiaotai-esp32](https://github.com/tangeai/xiaotai-esp32)
- XiaoTai Lierda: [tangeai/xiaotai-lierda](https://github.com/tangeai/xiaotai-lierda)

## Next steps

- **Browse by role**: Open the [Documentation hub](docs/README.en.md) for Quick Start, Troubleshooting, Products, Architecture/Porting, and Contributing.
- **Upgrade from 2.x to 3.0**: Read the [2.x to 3.0 migration guide](docs/migration/2.x-to-3.0.en.md) for board ID mappings, partition safety, and rollback steps.
- **Explore architecture & policies**: Read [Architecture and development](ARCHITECTURE.en.md), [Product manifests](products/README.md) (Chinese), and the [architecture PRD v2.1](docs/framework/architecture/prd-framework-architecture.md) (Chinese).

This repository's own code and documentation are licensed under the [MIT License](LICENSE). Third-party dependencies and assets are tracked in [Third-party assets](THIRD_PARTY.en.md).
