# MGKFB AI Toy Development Board BK7258

[Back to boards](../README.en.md) · [Firmware and release notes](../../downloads.en.md#sha-256)

[中文](README.md) · [English](README.en.md)

The default XiaoTai 3.0 [companion product](../../../products/companion/product.json) supports device-to-device calls, WeChat calls, AI voice dialing, web-managed group intercom and browser live view. See [call risks](#validation-status-and-limitations).

The `dual_eye` theme uses two 160×160 GC9D01 round displays for expressions and status. Neither screen shows incoming video. With the optional GC2145 and a compatible peer, calls support one-way video from this board with two-way audio. Without the camera, calls are audio only.

## Flashing

| File | Bytes | SHA-256 |
|---|---:|---|
| [v3.0.0_mgkfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_mgkfb-bk7258_all-app.bin) | 3,383,520 | `7a5c239db9c1b27931241e89bc13facb1bccc3b6edc79913fa61c4760a27f7f3` |

Before installation, compare the file digest with [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt). Stop on any mismatch.

For 3.0, get `v3.0.0_mgkfb-bk7258_all-app.bin` from the [v3.0.0 release](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0). Match the board ID and compare SHA-256 against `v3.0.0_SHA256SUMS.txt`. Stop on any mismatch.

**Back up factory firmware and radio frequency (RF) calibration first.** Use BKFIL at `0x0`, keeping calibration and factory data. Avoid chip erase and esptool. Communication processor (CP) `0x11000` and application processor (AP) `0x165000` are offsets inside the image.

After reboot, check the board ID and `3.0.0` (build 1000) in the serial log. If the handshake fails, check UART0 and the data cable, close other serial terminals and reset as prompted. The browser selection below covers the [2.x release](../../downloads.en.md#mgkfb-bk7258).

### Identify the board before flashing

| Board ID in the filename | Display and input |
|---|---|
| `mgkfb-bk7258` | Two GC9D01 displays, S1/S2/S3, no touch |
| [`lckfb-bk7258`](../lckfb-bk7258/README.en.md) | One ST7789V2 display with FT6336 touch |

The boards have different wiring. Never swap their images.

### Back up the original 8 MiB Flash

Close the serial monitor and connect UART0. Use the [Beken BKFIL command line](https://docs.riselink.ai/arminodoc/bk_idk/bk7258/en/v_ai_2.0.1/developer-guide/config_tools/bk_tool_bkfil.html) in a new folder.

Replace `7` with your COM port number (COM7 here). Check that `--help` lists `read -f` range support. Reset when prompted.

```text
bk_loader --help
bk_loader read -p 7 -f 0-800000
bk_loader read -p 7 -f 7fe000-1000,7ff000-1000
```

Ranges use hexadecimal start addresses and lengths. Save the full dump (8,388,608 bytes) and both 4,096-byte sectors separately. Compare each sector with the same offset in the dump. Stop before writing if a read fails or sizes or contents differ.

`0x7fe000` holds RF calibration (`sys_rf`). `0x7ff000` holds system network data (`sys_net`). Keep backups private and specific to this board.

### Flash with the browser (2.x archive)

Plug a USB data cable into the board’s communication Type-C port. Close any serial monitor using this port.

Before the first flash, back up the factory firmware and RF calibration data. Avoid a full-chip erase.

1. Open the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) in desktop Chrome or Edge. Select **博通集成 Beken（BK7258）**. Click **连接设备** and select the UART0 download port. If reset fails, keep the port connected and press reset or cycle power.
2. For 2.x, select **小钛固件**, **觅感 AI 玩具开发板 · BK7258（双屏眼睛）** and the matching `xiaotai` version. For a downloaded [release file](../../downloads.en.md#mgkfb-bk7258), use **本地 BIN** and select `v2.1.3_mgkfb-bk7258_all-app.bin`.
3. Confirm the complete image starts at `0x0` and click **开始烧录** (start flashing). Keep the board connected until **烧录过程** (flash log) reports completion.
4. After reboot, open **串口日志** (serial log) at 115200 baud. Look for board ID `mgkfb-bk7258` and compare the reported firmware version with the embedded version in the release notes.

![XiaoTai Web Flasher with mgkfb-bk7258 selected](../../images/flashing/xiaotai-mgkfb-bk7258.png)

### BKFIL for v3.0.0

Install Beken's official **BKFIL v4** for your computer:

| System | Official download directory |
|---|---|
| Windows | [Windows](https://dl.bekencorp.com/tools/bkfil/v4/gui/windows/) |
| macOS | [macOS](https://dl.bekencorp.com/tools/bkfil/v4/gui/macos/) |
| Linux | [Linux](https://dl.bekencorp.com/tools/bkfil/v4/gui/linux/) |

Choose the appropriate installer from the directory. See the [BKFIL v4 manual (Chinese)](https://docs.bekencorp.com/arminodoc/bk_app/bkfil_v4/zh_CN/latest/index.html) for UI and settings.

### BKFIL flashing steps

1. Choose the v3.0.0 full image above. Verify board ID and SHA-256.
2. Connect the board's communication Type-C port, close serial log terminals, open BKFIL, and use **Select Port** to choose the corresponding COM port.
3. Select the package's **`v3.0.0_mgkfb-bk7258_all-app.bin`** at **`0x00000000`**.
4. Start downloading and reset or power-cycle as prompted to complete the handshake. Wait for writing and verification, then power-cycle.
5. Open 115200-baud logs and verify board `mgkfb-bk7258` and the embedded version listed in the release notes before setup and binding.

The following screenshots come from the [official BKFIL v4 guide (Chinese)](https://docs.bekencorp.com/arminodoc/bk_app/bkfil_v4/zh_CN/latest/quick_start/quick_start_guide/quick_start_guide.html#id3), with controls marked in red.

**Select the port.** Click **Select Port**, choose this board's serial port, then **OK**. `COM11` and baud rates are official examples; use the port detected on your computer. `Baud` is the flashing rate; `AppResetBaud` is the application-reset communication rate.

![BKFIL port and baud-rate settings highlighted in red](../../images/flashing/bkfil-select-port.png)

**Select firmware.** Click **Select BIN** and choose the downloaded `v3.0.0_mgkfb-bk7258_all-app.bin`.

![BKFIL Select BIN control](../../images/flashing/bkfil-select-bin.png)

**Check the address and flash.** Set **Start Address** to **`0x0`**, check the file row, and click **Download** at the upper right. Reset or power-cycle as prompted and wait for completion. The path in the image is an example; use the MGKFB file selected above.

![BKFIL Download control and start address 0x0](../../images/flashing/bkfil-download.png)

| File | Purpose |
|---|---|
| `v3.0.0_mgkfb-bk7258_all-app.bin` | **Serial flashing**, starting at **`0x0`** |

Verify the BIN using its SHA-256 in the release notes.

Flashing uses UART0 (TX GPIO11, RX GPIO10). Back up factory firmware and RF calibration before first flashing. Use **Download** for ordinary updates, retaining data partitions.

**Full-chip erase removes this board's Flash-stored MAC, Wi-Fi, and binding data; the MAC may change after reboot.** For source builds, flash the `out/all-app.bin` listed under Building, also at `0x0`.

## First use

When the setup hotspot is ready, the device plays a local voice prompt. Scan a QR code only after connecting to Wi-Fi, for device binding or contact authorization. See [First use](../../../README.en.md#first-use).

1. Without saved Wi-Fi, join the displayed hotspot on your phone. Open `http://192.168.6.1`, choose 2.4 GHz Wi-Fi and submit the password. If it fails, check the network name, signal and password.
2. Reconnect the phone to the internet and open the [XiaoTai device page](https://xiaotai.chat/devices). Enter all six binding digits, including leading zeros. Use a fresh code if needed. Confirm the device is bound and online.
3. With the device idle and contacts synchronized, arrange a test call with the recipient. If a camera is fitted and live view enabled, check video on the device page.

The picture identifies the three buttons. In this orientation, S1 is nearest the communication Type-C port, S2 is in the middle, and S3 is nearest the mounting hole.

![MGKFB BK7258 buttons: S1 by communication Type-C, S2 center, S3 by mounting hole](images/button-locations.png)

### Buttons in XiaoTai 3.0

| State | Button | Result |
|---|---|---|
| Idle | Press S2 once / twice | Start AI / make a quick voice call |
| AI connecting | Double-press S2 | Cancel connection |
| AI speaking | Press S2 once | Interrupt playback and keep listening |
| AI listening, thinking or speaking | Hold S2 for at least 0.7 s | End AI and return to idle |
| AI active | Double-press S2 | Switch to a quick voice call. An empty contact list leaves AI active |
| Outgoing call | Press S2 once | Cancel |
| Incoming call | Press S2 once / twice or hold for 0.7 s | Answer with one press. Reject with two presses or a hold |
| In a call | Press S2 once | Hang up |
| Browser live view | Press S2 once | Stop talkback if active, otherwise close the view |
| Connected to a room | Hold S2 / release | Push to talk (PTT) / mute and listen |
| Any of these states | Press S1 / S3 once | Raise / lower volume by 10 percentage points |
| Idle | Hold S1 for 3 s | Set up Wi-Fi again and keep the binding. Holding S2 for 3 s does nothing |
| Idle | Hold S2 for 10 s or hold S1 and S3 together for 5 s | Factory reset. The combination suppresses Wi-Fi setup |

**Factory reset clears Wi-Fi and local binding data.** The reset request fires at the threshold. Release any buttons held during startup before using them.

Quick calls prefer the first available WeChat contact in platform order, then the first device not marked offline. If contacts fail to load, wait for sync. To call by name, start AI and say “Call Alex” using a saved name.

### Group intercom

On the web, go to **My Devices → Group Intercom** (我的设备 → 多人对讲) to create a room, assign the board or remove it. Wait for connection before using S2. The board cannot create rooms locally or join or leave by button. The `dual_eye` theme has no room details page or paginated member list.

## Specifications

| Item | Specification |
|---|---|
| Board | MGKFB AI Toy Development Board BK7258 |
| Chip | Beken BK7258 |
| Program Flash | 8 MiB |
| PSRAM | 16 MiB (hardware-confirmed; ~10.6 MiB dynamic AP heap) |
| Displays | Two GC9D01 SPI displays, each 160×160 |
| Input | S1 GPIO13, S2 GPIO12, S3 GPIO8, active low; no touch |
| Audio | Analog microphone; amplifier GPIO50; shared peripheral power GPIO52 |
| Camera | Optional GC2145, parallel DVP interface |
| Resource storage | 128 MB SD NAND (datasheet rating) |

See [Hardware IR](hardware-ir.json) for complete pins and evidence sources.

## Audio and video parameters

The 3.0 network default is mono G.711 A-law (PCMA, `alaw`) at 8 kHz. AI sessions use it in both directions by default. Requests specify `g711a` and responses may also say `alaw`. Local 16 kHz sampling does not determine the network rate.

For browser live view, device calls and WeChat, check the negotiated codec, counters and audible output separately. Check H.264 video with the optional GC2145 fitted. Verify reception on the phone independently of the dual displays.

## Environment and dependencies

Flashing releases does not require a development environment. For source builds, prepare:

- Beken AVDK SMP `release/v3.1.1.10`, commit `398cab28b938e69ba2071a597daf00845dd080b6`; [official SDK source](https://github.com/bekencorp/bk_avdk_smp/tree/release/v3.1.1.10).
- Linux or WSL2 with Git, Python 3, CMake, and Ninja.
- ARM GCC `10.3-2021.10`; select `gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2` from the [official toolchain directory](https://dl.bekencorp.com/tools/toolchain/arm/).
- TiRTC in `platforms/beken/third_party/tirtc`; see [Source provenance (Chinese)](../lckfb-bk7258/SOURCE_PROVENANCE.md) for compiler/library ABI requirements.

The build script defaults to `.tools/bk_avdk_smp-release-v3.1.1.10` for the SDK and `.tools/gcc-arm-none-eabi-10.3-2021.10/bin` for the compiler. Set `SDK_DIR` and `XIAOTAI_TOOLCHAIN_DIR` for other locations.

## Schematics and hardware sources

Board introductions and specification PDFs are on the [official MGKFB product page](https://www.moresense-tech.com/product/2112502712851202050.html). This project references the AI Toy Development Board Specification V1.0. [Hardware IR](hardware-ir.json) records its checksum, wiring evidence, and unknowns.

See also [Beken hardware references (Chinese)](https://docs.bekencorp.com/arminodoc/bk_aidk/bk7258/zh_CN/v2.0.1/hw-reference/index.html).

## Development directories

| Directory | Purpose |
|---|---|
| `boards/mgkfb/bk7258/` | Schema v2 declarative board manifest (`board.json`) and board notes |
| `products/companion/product.json` | Product capability and interaction manifest |
| `hal/beken/`, `hal/drivers/` | BK7258 HAL adapters, dual-eye split, and shared peripheral drivers |
| `port/beken/`, `net/beken/`, `net/rtc/tirtc/` | Chip interfaces, networking and real-time transport |
| `core/live/`, `core/cloud/` | Sessions, cloud assembly and binding |
| `firmware/beken/app/` | Shared 3.0 BK7258 AP/CP native project, partitions, and build entry |
| `docs/boards/mgkfb-bk7258/` | Hardware IR, bring-up notes, and validation records |

## Building

From the repository root:

```bash
python3 tools/build.py --validate
python3 tools/build.py --board mgkfb-bk7258 --product products/companion/product.json
```

This board uses the shared `firmware/beken/app/` project with dual eye displays and three physical keys declared in `board.json`; no variant selection is needed.
`tools/generate_3_0_config.py` generates board tables before compilation under:

```text
firmware/beken/app/build/mgkfb-bk7258/companion/default/
├── generated/         Generated board table and peripheral headers
└── out/
    ├── all-app.bin    Complete serial flash image (offset 0x0)
    ├── app_pack.rbl   Copied only if generated by the SDK
    ├── ap.bin / cp.bin
    └── ap.elf / cp.elf
```

The 3.0 firmware version comes from repository root `VERSION`, while `2.1.6 / 71` is kept as the 2.x regression baseline (see [ADR 0003 (Chinese)](../../adr/0003-beken-bk7258-platform.md)).
Package a local validation archive with:

```bash
python3 tools/package_validation_firmware.py --board mgkfb-bk7258 --product products/companion/product.json
```

See [Contributing](../../../CONTRIBUTING.en.md#firmware-versions-and-releases) for GitHub release workflow.

## Testing

```bash
python3 -m unittest discover -s tools/tests -v
bash tools/check.sh
```

Host tests cover button gestures, AI expressions, setup text, dual-display buffer ownership, media contracts, board isolation, and package identity. GPIO, display, audio, or camera changes also need hardware checks for displays, setup/binding, AI, WeChat calls, and H5 live view.

## Troubleshooting

Check the command list below. If `AT+LOGLEVEL` appears, record the original value with `ap_cmd xt AT+LOGLEVEL`. Use `ap_cmd xt AT+LOGLEVEL APP 4` briefly and restore the original level. Detailed logging adds load. Redact logs before sharing.

- **Wi-Fi setup unavailable.** Confirm network initialization, then check the hotspot and saved network status.
- **Setup page does not open:** connect to the hotspot and browse to `http://192.168.6.1`.
- **Display stays dark:** verify board/configuration, then GPIO52 power and GPIO25 backlight. LCD1 is the left eye: QSPI1 GPIO2/3/4, DC5, RESET45. LCD2 is the right eye: QSPI0 GPIO22/23/24, DC7, RESET6.
- **No camera image:** check GC2145 ID and sent-frame counts. Camera power is GPIO49, reset GPIO28, control bus GPIO42/43; DVP GPIO27 and 29…39 need correct multiplexing.
- **Volume or audio problems.** Try S1/S3, then check GPIO52 power and GPIO50 amplifier enable.
- **Quick call fails.** Confirm binding, contact synchronization and enabled call types.

For a cold boot, monitor CP UART0 at 115200 baud and power-cycle the board. Look for `armino app init` and `AP boot board=mgkfb-bk7258 product=companion`. With the console enabled, send the first line below and use only listed queries. Compare `AT+VERSION` with the embedded release version.

`ap_cmd` routes to the AP and `xt` forwards to XiaoTai. To restart, enter `reboot` directly at the CP prompt. This build omits `AT+RESTART` and `AT+INTENT`.

```text
ap_cmd xt AT+HELP
ap_cmd xt AT+VERSION
ap_cmd xt AT+NET
ap_cmd xt AT+CALL
```

If you only see CP help, check both prefixes. For missing commands, check the image and build options. See the [serial guide](../../development/SERIAL_COMMANDS.en.md).

## Validation status and limitations

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) (build 1000) passed build and host checks. Hardware validation of the rebuilt release image is pending.

Device-to-device calls and AI voice dialing passed on this board with XiaoTai 3.0. Room controls and reset gestures still need hardware validation.

Frequent WeChat voice answers may time out. Repeated hangups may reset the board. If this occurs, stop repeating the sequence and record the version, steps, timestamps and reset cause in a redacted log.

[Earlier hardware records (Chinese)](VALIDATION.md) cover their specific builds. Long runs, weak networks, double-talk echo control, volume persistence and dual-screen recovery need hardware tests. Confirm the PCB revision, flash device ID, reference resistor and amplifier timing on the board.
