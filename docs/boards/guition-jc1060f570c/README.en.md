# GUITION JC1060F570C

[Back to the board catalog](../README.en.md) · [Firmware downloads and release notes](../../downloads.en.md#guition-jc1060f570c)

[中文](README.md) · [English](README.en.md)

Board ID: `guition-jc1060f570c`. A 7-inch 1024×600 touch screen with an ESP32-S31 and no camera, meant for indoor use:
AI conversation, device intercom, WeChat voice calls, group talk, and a door indoor unit that shows the door camera.

This board belongs to the **XiaoTai ESP32 line**. Its source is in [`firmware/xiaotai-esp32`](../../../firmware/xiaotai-esp32/README.md),
its firmware comes from that line's own [Releases](https://github.com/tangeai/xiaotai-esp32/releases/latest), and it has its own version numbers.

## Flashing

### Check the board

Check the model on the order or on the back of the board: GUITION JC1060F570C with the ESP32-S31-WROOM-3-N16R16V module.
Other sizes or chips in the same product family cannot use this firmware.

### Download the firmware

In the Assets list of the [XiaoTai ESP32 line's Releases](https://github.com/tangeai/xiaotai-esp32/releases/latest),
download the full image whose name contains `guition-esp32s31` and ends in `_merged.bin`.

The current release is
[v0.5.3_guition-esp32s31_merged.bin](https://github.com/tangeai/xiaotai-esp32/releases/download/v0.5.3/v0.5.3_guition-esp32s31_merged.bin),
SHA-256 `a24d864b29b1fcd800f6595df798030b74134765d42806117e886e47b80114b0`.

### Write it to the board

Connect the board's USB-C port (native chip USB; no driver is needed). You do not need to enter download mode by hand:
the flashing tool resets the chip into it. Close any log terminal that holds the serial port first.

The full image is written at `0x0` and replaces the saved Wi-Fi and binding, so set up Wi-Fi and bind again afterwards.

1. Open [esptool-js](https://espressif.github.io/esptool-js/) in Chrome or Edge, click **Connect**, and pick the board's serial port.
2. Enter `0x0` as **Flash Address** and choose the downloaded `_merged.bin` file.
3. Click **Program**. `Hash of data verified.` in the log means the image was written and checked; the screen then shows the Wi-Fi setup page.

The command line works too. Use the chip name `esp32s31` and an esptool that knows this chip, such as the one in ESP-IDF 6.1:

```bash
esptool --chip esp32s31 -p <port> -b 460800 write-flash 0x0 v0.5.3_guition-esp32s31_merged.bin
```

## First use

1. **Wi-Fi**: on the Wi-Fi setup page, join the open hotspot that starts with `XiaoTai-` from a phone; "no internet" is expected.
   Most phones open the setup page by themselves; otherwise open `http://192.168.6.1`. Choose a 2.4 GHz Wi-Fi with internet access, enter the password, and submit.
2. **Binding**: once online, the device shows a six-digit code. Put the phone back on the internet, open the
   [XiaoTai console](https://xiaotai.chat/devices) and click "Add device", or use the XiaoTai mini program in WeChat, and enter the code.
   If the code expires, use the new one on the screen.
3. **Start talking**: after binding, the home page shows the XiaoTai character. Tap her face or the middle of her body to start an AI conversation.

Swipe left or right on the home page to reach the four door-mode pages and the alarm page. To change Wi-Fi, open
"Settings → Network" from the menu, disconnect, and set up Wi-Fi again.
The features are described in the line's [user guide](../../../firmware/xiaotai-esp32/docs/使用说明.md) (Chinese).

## Specifications

| Item | Value |
|---|---|
| Chip / framework | ESP32-S31, 320 MHz CPU / **ESP-IDF v6.1.0** |
| Module and memory | ESP32-S31-WROOM-3-N16R16V: 16 MB flash / 16 MB octal PSRAM (200 MHz) |
| Display / touch | 7-inch IPS 1024×600, 16-bit RGB parallel / GT911 (I²C 0x5D) |
| Audio | ES8389 codec, one microphone plus electrical echo reference; NS4150 amplifier |
| Camera | None |
| Network | Wi-Fi 6 |
| Interaction | `touch-full` / `large` |

The SD card, 100 Mbit Ethernet, RX8025T clock, RS485, and battery charger on the board are not used by XiaoTai.

## Audio and video parameters

Capture and playback run at 16 kHz mono; echo cancellation uses the one microphone and the reference at 16 kHz.
The network formats are:

| Scene | Codec and rate | Notes |
|---|---|---|
| AI conversation | Opus / 16 kHz both ways, 20 ms packets | If the server refuses Opus, that conversation ends and G.711 is used until restart |
| Device intercom, group talk | PCMA (G.711 A-law) / 8 kHz both ways | Video calls with other devices show only the other side's picture |
| WeChat calls | PCMA / 8 kHz both ways | Incoming WeChat video calls are answered as voice |
| Live view | Sends audio; receives PCMA / 8 kHz only | No camera, so no picture is sent |

## Environment and dependencies

On this line the ESP32-S31 builds only with **ESP-IDF v6.1.0**, commit `fff9895c82d744c7237be8847347bdd1b07c6643`;
the build entry checks that the active ESP-IDF is that commit. ESP32-S31 is a preview target in ESP-IDF 6.1.

`scripts/fetch_tirtc.py` downloads the TiRTC SDK 2.6.3 package for ESP32-S31 on the 6.1 line and checks it against its contract.

While that line's packages are not on the release site yet, install them from a local folder with `--from <folder with the .tgz>`;
see the [TiRTC SDK notes](../../../firmware/xiaotai-esp32/components/tirtc_sdk/README.md) (Chinese).

Main components: LVGL 9.5.0, esp-sr 2.6.1, esp_audio_codec 2.6.2, esp_codec_dev 1.6.2, esp_lcd_touch_gt911 1.2.1.
Every resolved version and hash is in `firmware/xiaotai-esp32/profiles/dependency-locks/idf6.1/xiaotai-jc1060f570c-native.lock`.

## Schematics and hardware sources

The vendor package `JC1060F570C_I_W_Y.zip` comes from GUITION's official download site. It contains the schematic
`JC1060F570_V1.0.pdf` and ESP-IDF example projects. Pins come from the example's generated board configuration; the schematic confirms them.

Pins, peripherals, and wiring notes are in the line's [board package notes](../../../firmware/xiaotai-esp32/boards/guition/jc1060f570c/README.md) (Chinese):
I²C0 SDA GPIO2 / SCL GPIO3, display PCLK GPIO40, backlight GPIO52, ES8389 I2S0 BCLK 54 / WS 47 / DIN 16 / DOUT 56, amplifier enable GPIO42.

## Development

The XiaoTai ESP32 line is organized as board packages plus product manifests:

- the board package `firmware/xiaotai-esp32/boards/guition/jc1060f570c/` declares the chip, memory, display, touch, and audio parts;
- the product manifest `firmware/xiaotai-esp32/products/xiaotai-jc1060f570c/product.json` selects applications and feature modules;
- shared code lives in the line's `sdk/`, `apps/`, and `components/`, with no per-board branches.

A complete walk-through of adding a board is in [new board bring-up](../../../firmware/xiaotai-esp32/docs/新板接入.md),
and the overall structure is in the [architecture overview](../../../firmware/xiaotai-esp32/docs/架构总览.md) (both Chinese).

## Building

Activate ESP-IDF v6.1.0, then run from the repository root:

```bash
python3 tools/build.py --board guition-jc1060f570c
```

This calls the line's own build entry, the same as running
`python3 scripts/build.py guition/jc1060f570c --name xiaotai-jc1060f570c` in `firmware/xiaotai-esp32`.
Output goes to `firmware/xiaotai-esp32/build/xiaotai-jc1060f570c/sdk-firmware-idf6.1/`.

Add `--variant diagnostics` for the bench build with serial diagnostic commands. The line packages its firmware in its own release flow,
so `tools/build.py --release` and `tools/package_validation_firmware.py` skip this board.

## Testing

On Linux or WSL, run from `firmware/xiaotai-esp32`:

```bash
python3 -B scripts/sdk_selection.py --check --strict
python3 -B tests/fetch_components.py --download --set all
python3 -B tests/sdk/run.py --board guition/jc1060f570c --skip-dependency-tests -j 2
python3 -B tests/sdk/product/run.py --product xiaotai-jc1060f570c --ledger-report-only
```

These host tests cover board selection, part drivers, and the product's business flows. `bash tools/check.sh` in this repository
validates the board manifest, and a separate CI job runs the line's full host test suite.

## Troubleshooting

- **The flashing tool cannot connect**: use a USB cable that carries data, plug into the USB-C port, and close other programs using the port.
- **Black screen or reboot loop after flashing**: replug the USB cable; check that the file name contains `guition-esp32s31` and the address is `0x0`.
- **The build stops at the ESP-IDF check**: the active ESP-IDF is not the official v6.1.0 commit; activate v6.1.0 and build again.
- **The build stops at the TiRTC package check**: install the 6.1 line package as described in [Environment and dependencies](#environment-and-dependencies), then build again.

More symptoms are in the line's [FAQ](../../../firmware/xiaotai-esp32/docs/常见问题.md),
and serial commands in [AT commands](../../../firmware/xiaotai-esp32/docs/AT指令.md) (both Chinese).

## Validation status and limitations

The download page offers the firmware of the XiaoTai ESP32 line's v0.5.3 release. Features and changes of each version are in the line's
[CHANGELOG](../../../firmware/xiaotai-esp32/CHANGELOG.md).

- No camera: no picture is sent, and incoming WeChat video calls are answered as voice.
- Builds only with ESP-IDF 6.1; the 6.1.1 used by the other ESP32 boards here does not apply to this board.
- The SD card, Ethernet, RTC, RS485, and battery charger are not used yet.
