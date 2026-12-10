# Tange XiaoTai · Open-source AI Audio and Video Firmware

[Quick start](README.en.md) · [Architecture and development](ARCHITECTURE.en.md) · [Contributing](CONTRIBUTING.en.md) · [Documentation](docs/README.en.md)

[中文](README.md) · [English](README.en.md)

XiaoTai provides **WeChat calls, browser live view and two-way audio, device intercom, and AI (artificial intelligence) chat**. Flash released firmware for ESP32 and BK7258 in a desktop browser. Build the XiaoTai application from source for Luckfox Pico Ultra W (RV1106) and install it on Buildroot Linux.

![XiaoTai features: AI chat, WeChat calls, device intercom, and remote real-time audio and video](docs/images/xiaotai.gif)

▶ [Watch demo video on Bilibili (Chinese)](https://www.bilibili.com/video/BV1JpsP63EhY/) · **Quick start** · Choose a board → [find and flash its latest stable release](#flash-the-firmware) or [install the RV1106 application](docs/boards/rv1106/README.en.md#flashing) → configure Wi-Fi → bind the device.

**Online service**: Individuals can self-register and bind devices on [xiaotai.chat](https://xiaotai.chat) with no usage or time cap for test devices. WeChat voice calls work via the Tange XiaoTai Mini Program with no extra credentials required; custom model APIs and self-hosted backends are also supported.

## Choose a board and firmware

Match the physical model, PCB (printed circuit board) revision, and display variant; firmware is not interchangeable just because boards share a chip.

| Board image | Model and board ID | Form factor & key features | Download & guide |
|---|---|---|---|
| <img src="docs/images/boards/lckfb-esp32s3.webp" alt="LCKFB ShiZhanPai ESP32-S3 board" width="180"> | LCKFB ShiZhanPai ESP32-S3<br>PCB V1.0.1<br>`lckfb-esp32s3` | 320×240 touchscreen<br>WeChat voice calls, browser live view & intercom, AI chat | [Downloads](docs/downloads.en.md#lckfb-esp32s3)<br>[Flashing guide](docs/boards/lckfb-esp32s3/README.en.md#flashing) |
| <img src="docs/images/boards/lckfb-bk7258.webp" alt="LCKFB ShiZhanPai BK7258 board" width="180"> | LCKFB ShiZhanPai BK7258<br>`lckfb-bk7258` | Touchscreen + buttons<br>WeChat voice calls, browser live view & intercom, AI chat, group intercom | [Downloads](docs/downloads.en.md#lckfb-bk7258)<br>[Flashing guide](docs/boards/lckfb-bk7258/README.en.md#flashing) |
| <img src="docs/images/boards/waveshare-esp32p4-touch-lcd-43c-v10.webp" alt="Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 board" width="180"> | Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3<br>PCB V1.0<br>`waveshare-esp32p4-touch-lcd-43c-v10` | 4.3" 800×480 touchscreen<br>WeChat audio/video calls, browser live view & intercom, AI chat | [Downloads](docs/downloads.en.md#waveshare-esp32p4-touch-lcd-43c-v10)<br>[Flashing guide](docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.en.md#flashing) |
| <img src="docs/images/boards/m5stack-cores3-lite.webp" alt="M5Stack CoreS3-Lite board" width="180"> | M5Stack CoreS3-Lite<br>K128-Lite · ILI9342C display<br>`m5stack-cores3-lite` | 320×240 touchscreen<br>WeChat voice calls, browser live view & intercom, AI chat, group intercom | [Downloads](docs/downloads.en.md#m5stack-cores3-lite)<br>[Flashing guide](docs/boards/m5stack-cores3-lite/README.en.md#flashing) |
| <img src="docs/images/boards/mgkfb-bk7258.webp" alt="MGKFB BK7258 AI toy board with dual-eye displays" width="180"> | MGKFB BK7258 AI toy board<br>Dual-eye displays · 8 MiB Flash<br>`mgkfb-bk7258` | Dual-eye displays + physical buttons<br>WeChat voice calls, browser live view & intercom, AI chat | [Downloads](docs/downloads.en.md#mgkfb-bk7258)<br>[Flashing guide](docs/boards/mgkfb-bk7258/README.en.md#flashing) |
| <img src="firmware/rk/rv1106/luckfox-pico-ultra-w/docs/assets/luckfox-pico-ultra-w.png" alt="Luckfox Pico Ultra W hardware" width="180"> | Luckfox Pico Ultra W<br>Rockchip RV1106<br>`rv1106` | 720×720 touchscreen, MIS5001 camera<br>Browser live view, AI chat | [Build from source](docs/boards/rv1106/README.en.md#build)<br>[Flashing and installation](docs/boards/rv1106/README.en.md#flashing) |

See the [complete board catalog](docs/boards/README.en.md) and [Firmware downloads](docs/downloads.en.md) for full specs and archives.

Example pictures:

<img src="docs/images/boards/example-av-1.webp" alt="Remote picture during a WeChat video call" width="240"> <img src="docs/images/boards/example-av-2.webp" alt="WeChat voice call" width="240"> <img src="docs/images/boards/example-av-3.webp" alt="AI reply" width="240">

## Flash the firmware

For RV1106, use the Luckfox tools to flash Buildroot Linux first, then use USB ADB to install and update the XiaoTai application. [RV1106 flashing and installation](docs/boards/rv1106/README.en.md#flashing)

For ESP32 and BK7258 boards:

1. **Find the latest stable release for your board.** Use its Downloads link above or match its model, PCB revision, and display variant on the [firmware downloads page](docs/downloads.en.md). Release versions can differ by board.
2. **Select the chip family and connect.** Connect the board with a data-capable USB cable and close any software using the serial port. Open the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) in desktop Chrome or Edge. Select **Espressif (ESP32 family)** for ESP32-S3 or ESP32-P4, or **Beken (BK7258)** for BK7258. Click **Connect device** and follow your board's flashing guide above to select the serial port and enter download mode. For a first flash on BK7258, back up factory calibration data and avoid full-chip erase.
3. **Select the firmware and flash.** Under **Xiaotai firmware**, match **Board model** to your hardware. For example, select the 4.3-inch model for the Waveshare P4. Under **Firmware version**, choose the stable version listed on the downloads page with the `· xiaotai` suffix. If the online catalog lacks your board or that version, download the full image from your board's entry and open it under **Local BIN**. Use `_merged.bin` for ESP32-S3 or ESP32-P4, or `_all-app.bin` for BK7258. Verify the full image starts at `0x0`, then click **Start flashing**. ESP32 full images overwrite Wi-Fi and binding settings.

![Local BIN in the production web flasher showing the full image start address 0x0](docs/images/flashing/web-flasher-local-bin.en.png)

The screenshot shows the ESP32 family as an example. Get your full image from your board's entry on the [firmware downloads page](docs/downloads.en.md).

## First use

1. **Configure Wi-Fi.** For ESP32 and BK7258, connect to the board's `XiaoTai-XXXX` hotspot after boot ("no internet" is expected). Visit `http://192.168.6.1` if the portal does not open, then enter your 2.4 GHz Wi-Fi credentials. On RV1106, tap the Wi-Fi icon on the touchscreen home screen. [RV1106 first use](docs/boards/rv1106/README.en.md#first-use)
2. **Bind the device**: Reconnect to the internet, open the [XiaoTai devices page](https://xiaotai.chat/devices), and enter the six-digit code shown or spoken by the device under Add device.
3. **Start using**: Start AI chat or WeChat calls on the device, and open live view and two-way audio on the web page. Boards such as LCKFB ESP32-S3 use WeChat voice calls while streaming camera video to browser live view; see each board guide for details.
4. **Reset and troubleshoot**: On ESP32 and BK7258, to change Wi-Fi or rebind, use Device settings → Reset device on touchscreens (see the board guide for button/serial reset) and avoid arbitrary full-chip erase. Check the board guide's troubleshooting section first; include board ID, firmware version, audio/video direction, and serial logs when reporting issues. On RV1106, use the [board guide](docs/boards/rv1106/README.en.md#first-use).

## Get involved

Pick the entry point that fits you:

- **Flash and try it.** Follow the [flashing steps](#flash-the-firmware) to select firmware for your board. Use [GitHub Discussions](https://github.com/tangeai/xiaotai/discussions) to share photos or ask setup questions.
- **Help without writing firmware**: Submit serial logs, board photos matching the exact PCB revision, flashing troubleshooting notes, or fixes for Chinese/English documentation mismatches.
- **Write code or add a board**: Start with issues labeled [`good first issue`](https://github.com/tangeai/xiaotai/labels/good%20first%20issue), or follow [Adding a board](CONTRIBUTING.en.md#adding-a-board) to register new hardware.

Please follow the [community Code of Conduct](CODE_OF_CONDUCT.md#english) when participating. See the [Security Policy](SECURITY.md#english) for vulnerability reporting.

## Build from source

You do not need a development environment to use prebuilt firmware. For development, clone the source and inspect the board registry:

```bash
git clone https://github.com/tangeai/xiaotai.git
cd xiaotai
python3 tools/build.py --list-boards
python3 tools/build.py --validate
```

Install the toolchain and dependencies from your [board guide](docs/boards/README.en.md), then run these commands from the repository root:

```bash
# Replace <board-id> with the board ID from the table above
python3 tools/build.py --board <board-id> --dry-run
python3 tools/build.py --board <board-id>
```

The native projects in this repository use the following SDKs and compilers.

| Platform | Boards | SDK and pinned commit | Compiler |
|---|---|---|---|
| ESP32-S3 | LCKFB ShiZhanPai ESP32-S3, M5Stack CoreS3-Lite | Espressif ESP-IDF v6.1.1 ([`051e4c4`](https://github.com/espressif/esp-idf/commit/051e4c4eb20346e043cdd47bc388fde75ff8af63)) | `xtensa-esp-elf-gcc 15.2.0` |
| ESP32-P4 | Waveshare ESP32-P4 4.3-inch V1.0 | Espressif ESP-IDF v6.1.1 ([`051e4c4`](https://github.com/espressif/esp-idf/commit/051e4c4eb20346e043cdd47bc388fde75ff8af63)) | `riscv32-esp-elf-gcc 15.2.0` |
| BK7258 | LCKFB ShiZhanPai BK7258, MGKFB BK7258 AI toy board | Beken BK-AVDK SMP `release/v3.1.1.10` ([`398cab2`](https://github.com/bekencorp/bk_avdk_smp/commit/398cab28b938e69ba2071a597daf00845dd080b6)) | `arm-none-eabi-gcc 10.3.1` (`10.3-2021.10`) |
| RV1106 | Luckfox Pico Ultra W | Luckfox Pico Buildroot ([`824b817`](https://github.com/LuckfoxTECH/luckfox-pico/commit/824b817f889c2cbff1d48fcdb18ab494a68f69d1)) | `arm-rockchip830-linux-uclibcgnueabihf-gcc` |

For RV1106, prepare the SDKs using the [RV1106 build guide](docs/boards/rv1106/README.en.md#environment-and-dependencies), then run `python3 tools/build.py --board rv1106` to create an application package for ADB installation.

Before building for ESP32-S3 or ESP32-P4, run `. tools/activate_esp_idf.sh` and check the version with `idf.py --version`. For M5, also select the display variant documented in its guide.
`tools/build.py` dispatches to each board's native project. See [Contributing](CONTRIBUTING.en.md) for testing, packaging, and release requirements.

## Related repositories

Use this repository to develop for the boards above. The following repositories cover other hardware lines.

- XiaoTai ESP32: [tangeai/xiaotai-esp32](https://github.com/tangeai/xiaotai-esp32)
- XiaoTai Lierda: [tangeai/xiaotai-lierda](https://github.com/tangeai/xiaotai-lierda)

## Next steps

- Share photos, ask setup questions, or discuss new boards in [GitHub Discussions](https://github.com/tangeai/xiaotai/discussions).
- See the top navigation for architecture, media lifecycle, and contributing guides.

This project's own source code and documentation use the [MIT License](LICENSE); third-party dependencies and assets are listed in [Third-party assets](THIRD_PARTY.en.md).
