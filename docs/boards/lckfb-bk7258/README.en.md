# LCKFB BK7258

[Back to boards](../README.en.md) · [Firmware and release notes](../../downloads.en.md#sha-256)

[中文](README.md) · [English](README.en.md)

`lckfb-bk7258` has a single touchscreen and buttons. Its wiring differs from the MGKFB dual-display board. Setup and diagnostics assume the default XiaoTai product.

## Flashing

| File | Bytes | SHA-256 |
|---|---:|---|
| [v3.0.0_lckfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_lckfb-bk7258_all-app.bin) | 2,992,960 | `b3dda4a09b3b71ebaad485f841ef1689aa420f39b339a71cfcf934e7d83e5872` |

Before installation, compare the file digest with [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt). Stop on any mismatch.

For 3.0, get `v3.0.0_lckfb-bk7258_all-app.bin` from the [v3.0.0 release](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0). Match the board ID and compare SHA-256 against `v3.0.0_SHA256SUMS.txt`. Stop on any mismatch.

**Back up factory firmware and radio frequency (RF) calibration first.** Use BKFIL at `0x0`, keeping calibration and factory data. Avoid chip erase and esptool. Communication processor (CP) `0x11000` and application processor (AP) `0x165000` are offsets inside the image.

After reboot, check the board ID and `3.0.0` (build 1000) in the serial log. If the handshake fails, check UART0 and the data cable, close other serial terminals and reset as prompted. The browser selection below covers the [2.x release](../../downloads.en.md#lckfb-bk7258).

### Flash with the browser (2.x archive)

Use a USB data cable and follow the [LCKFB wiring guide](https://wiki.lckfb.com/zh-hans/szpi-bk7258/szpi-bk7258/basic/burn.html). Close any serial monitor using this port.

Before the first flash, back up the factory firmware and RF calibration data. Avoid a full-chip erase.

1. Open the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) in desktop Chrome or Edge. Select **博通集成 Beken（BK7258）**. Click **连接设备** and select the UART0 download port. If reset fails, keep the port connected and press reset or cycle power.
2. For 2.x, select **小钛固件**, **立创实战派开发板 · BK7258** and the matching `xiaotai` version. For a downloaded [release file](../../downloads.en.md#lckfb-bk7258), use **本地 BIN** and select `v2.1.3_lckfb-bk7258_all-app.bin`.
3. Confirm the complete image starts at `0x0` and click **开始烧录** (start flashing). Keep the board connected until **烧录过程** (flash log) reports completion.
4. After reboot, open **串口日志** (serial log) at 115200 baud. Look for board ID `lckfb-bk7258` and compare the reported firmware version with the embedded version in the release notes.

![XiaoTai Web Flasher with lckfb-bk7258 selected](../../images/flashing/xiaotai-lckfb-bk7258.png)

### BKFIL for v3.0.0

Install Beken's official **BKFIL v4** for your computer:

| System | Official download directory |
|---|---|
| Windows | [Windows](https://dl.bekencorp.com/tools/bkfil/v4/gui/windows/) |
| macOS | [macOS](https://dl.bekencorp.com/tools/bkfil/v4/gui/macos/) |
| Linux | [Linux](https://dl.bekencorp.com/tools/bkfil/v4/gui/linux/) |

Choose the appropriate installer.

The [BKFIL v4 manual (Chinese)](https://docs.bekencorp.com/arminodoc/bk_app/bkfil_v4/zh_CN/latest/index.html) describes settings; the [official LCKFB flashing tutorial (Chinese)](https://wiki.lckfb.com/zh-hans/szpi-bk7258/szpi-bk7258/basic/burn.html) covers wiring, reset, and the download handshake.

### BKFIL flashing steps

1. Choose the v3.0.0 full image above. Verify board ID and SHA-256.
2. Connect as described in the LCKFB tutorial and close serial log terminals. Open BKFIL and use **Select Port** to select this board.
3. Click **Select BIN**, choose **`v3.0.0_lckfb-bk7258_all-app.bin`**, set **Start Address** to **`0x00000000`**, and check the file row.
4. Click **Download**, reset or power-cycle as prompted, and wait for writing and verification. Power-cycle afterward.
5. Open 115200-baud logs and verify board `lckfb-bk7258` and the embedded version listed in the release notes before setup and binding.

The official BKFIL screenshots mark controls in red. Ports, paths, and baud rates are examples; select your detected device and the LCKFB BIN above. `Baud` is the flashing rate; `AppResetBaud` is the application-reset communication rate.

**Select the port.** Click **Select Port**, choose the board, then **OK**.

![BKFIL port and baud settings](../../images/flashing/bkfil-select-port.png)

**Select firmware.** Click **Select BIN** and select `v3.0.0_lckfb-bk7258_all-app.bin`.

![BKFIL Select BIN](../../images/flashing/bkfil-select-bin.png)

**Check the address and download.** Use **`0x0`**, check the file, and click **Download**.

![BKFIL Download and start address 0x0](../../images/flashing/bkfil-download.png)

| File | Purpose |
|---|---|
| `v3.0.0_lckfb-bk7258_all-app.bin` | **Serial flashing** at **`0x0`** |

Use the BIN SHA-256 in the release notes to verify the download. Back up factory firmware and RF calibration before initial flashing. Preserve calibration, factory-data, and credential partitions during ordinary updates; do not erase the whole chip.

For source builds, flash the `out/all-app.bin` under Building, also at `0x0`.

## First use

Confirm `all-app.bin` was fully flashed and the board rebooted normally before setup and binding.

### 1. Configure Wi-Fi

When the setup hotspot is ready, the device plays a local voice prompt. Scan a QR code only after connecting to Wi-Fi, for device binding or contact authorization. See [First use](../../../README.en.md#first-use).

When setup starts because no network is saved or a connection failed, join the `XiaoTai-XXXX` hotspot shown on the screen. “No internet” is expected. Open `http://192.168.6.1`, choose 2.4 GHz Wi-Fi and submit. If the hotspot returns, check the password and signal.

### 2. Bind the device

Reconnect your phone to the internet. Open the [XiaoTai device page](https://xiaotai.chat/devices). Scan the QR code or add the device with all six digits, including leading zeros. Use the new code if it expires. Check that binding succeeds and the device comes online.

### 3. Try features and recover

On the home screen, tap the phone. With no contacts and WeChat enabled, follow the authorization guide. One contact opens details and multiple contacts open the list. Choose a supported call type, then verify the device returns to idle after the call.

For connection problems, check [network status](#troubleshooting) and retry setup. Keep the binding intact when diagnosing a weak signal.

## Specifications

| Item | Details |
| --- | --- |
| Board ID | `lckfb-bk7258` |
| Chip and platform | BK7258 / BK-AVDK SMP 3.1.1.10 (pinned SDK configuration; validation scope below) |
| Storage and memory | 8 MiB Flash, 16 MiB PSRAM, 640 KiB SRAM (current partition/memory configuration declarations) |
| Display and touch | ST7789V2 SPI display, FT6336 touch |
| Audio | On-chip ADC/DAC, microphone, speaker and amplifier |
| Camera | Parallel DVP camera. The manifest lists GC0308 and GC2145 |
| Network | 2.4 GHz Wi-Fi |
| Features | H5 live view/two-way audio, AI conversation, device calls, WeChat VoIP |

Photos clearly identifying PCB revision still need archiving. Check physical markings and startup probe reports. Flash, PSRAM, and SRAM values above come from partition/memory configuration. AP startup shows about 10.6 MiB of dynamic PSRAM heap, which is the AP allocation, not total physical capacity.

The AP probe cannot currently read Flash JEDEC ID, so 8 MiB Flash is not a runtime-measured capacity.

## Audio and video parameters

The 3.0 network default is mono G.711 A-law (PCMA, `alaw`) at 8 kHz. AI sessions use it in both directions by default. Requests specify `g711a` and responses may also say `alaw`. Local 16 kHz sampling does not determine the network rate.

For browser live view, device calls and WeChat, check the negotiated codec, counters and audible output separately. Check the installed GC0308 or GC2145 for the first H.264 frame, rate, drops and orientation. The source manifest declares `rotation=1`. Verify on hardware.

## Environment and dependencies

Flashing a release does not require a development environment. Source builds require:

| Dependency | Pinned version or file | Source | SHA-256 |
| --- | --- | --- | --- |
| Host | Linux/WSL2, Git, Python 3 | [Git](https://git-scm.com/downloads), [Python](https://www.python.org/downloads/) | — |
| BK-AVDK SMP | `release/v3.1.1.10`, commit `398cab28b938e69ba2071a597daf00845dd080b6` | [Official release](https://github.com/bekencorp/bk_avdk_smp/releases/tag/release%2Fv3.1.1.10) | — |
| C/C++ compiler | `arm-none-eabi-gcc 10.3.1 20210824`, `gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2` | [Official Arm toolchains](https://dl.bekencorp.com/tools/toolchain/arm) | `97dbb4f019ad1650b732faffcc881689cedc14e2b7ee863d390e0a41ef16c9a3` |
| TiRTC-Nano | Locally delivered `tirtc__beken-bk7258__gcc-arm-none-eabi-10.3-2021.10__v2.6.3__mini`; manifest targets BK-AVDK 3.1.1.10 | Public download URL unconfirmed | Project static library: `77b2b91c1d98cfd3035b61d3f453541deff0eacc3b7df34fada1d55abcc55478` |
| Vendor components | AP/CP multimedia, network, display, touch, digital video port (DVP), and audio | [SDK source](https://github.com/bekencorp/bk_avdk_smp/tree/398cab28b938e69ba2071a597daf00845dd080b6) | — |

The project has independent AP/CP configuration, partitions, TLS libraries, and TiRTC static libraries. Compiler and library binary interfaces must match.

For first-time BK7258 development, prepare the host using [LCKFB environment setup (Chinese)](https://wiki.lckfb.com/zh-hans/szpi-bk7258/szpi-bk7258/basic/programming-environment-setup.html).

Then read the [AP/CP dual-image architecture (Chinese)](https://wiki.lckfb.com/zh-hans/szpi-bk7258/szpi-bk7258/advanced-guide/ap-cp-architecture.html).

Use [Beken BK7258 SDK documentation](https://docs.bekencorp.com/arminodoc/bk_avdk_smp/smp_doc/bk7258/en/v3.1.1/index.html) for build options and platform interfaces.

## Schematics and hardware sources

| Material | Version | Link | SHA-256 | Status |
| --- | --- | --- | --- | --- |
| Official BK7258 SMP documentation | v3.1.1 | [Documentation](https://docs.bekencorp.com/arminodoc/bk_avdk_smp/smp_doc/bk7258/en/v3.1.1/index.html) | — | Available |
| BK7258 datasheet | — | [PDF](https://docs.bekencorp.com/spec/BK7258/BK7258%C2%A0Datasheet.pdf) | — | Available |
| Official hardware index | v3.1.1 | [Documentation](https://docs.bekencorp.com/arminodoc/bk_ai_smp/bk7258/en/v3.1.1/hw-reference/index.html) | — | Available |
| Official LCKFB BK7258 environment tutorial | — | [Tutorial (Chinese)](https://wiki.lckfb.com/zh-hans/szpi-bk7258/szpi-bk7258/basic/programming-environment-setup.html) | — | Available; not a substitute for schematics |

Hardware IR and on-board validation establish pin and peripheral findings.

## Development directories

Familiarity with C, Git, and serial logs is required. The project builds application-core (AP) and communication-core (CP) images separately, then packages the complete flash image.

### Directory structure

```text
xiaotai/
├── boards/lckfb/bk7258/                       LCKFB v2 board manifest and notes
├── products/companion/product.json            Product feature and interaction manifest
├── hal/beken/, hal/drivers/                   BK7258 HAL and shared ST7789/FT6336 drivers
├── port/beken/, net/beken/                    BK7258 port, network, and TiRTC glue
├── firmware/beken/app/                        Shared BK7258 3.0 AP/CP SDK project
│   ├── main/                                  Minimal AP entry (xiaotai_app_start)
│   ├── ap/, cp/                               Shared AP/CP configs and startup
│   ├── partitions/                            8 MiB Flash partition and RAM layout
│   └── tools/                                 Shared build.sh and Kconfig renderer
└── docs/boards/lckfb-bk7258/                  Probe reports, hardware notes, and records
```

`build/`, `output/`, and `tools/__pycache__/` are generated directories. Do not edit them directly or make source depend on them.

### Find code by task

| Task | Start here | Boundary |
| --- | --- | --- |
| Model, build entry, capabilities | [`board.json`](../../../boards/lckfb/bk7258/board.json) | v2 declarative manifest targeting `firmware/beken/app/` |
| GPIO, power, buttons, touch, display, camera, audio wiring | [`board.json`](../../../boards/lckfb/bk7258/board.json), [Pin reference (Chinese)](BK7258_SCHEMATIC_REFERENCE.md) | Pins and peripherals are declared in `board.json` |
| AP/CP startup and composition | [`main/main.c`](../../../firmware/beken/app/main/main.c), [`cp/cp_main.c`](../../../firmware/beken/app/cp/cp_main.c), [`ap/CMakeLists.txt`](../../../firmware/beken/app/ap/CMakeLists.txt) | CP starts the platform; AP boots via `xiaotai_app_start()` |
| Calls, rooms and AI | [`core/live/`](../../../core/live/), [`common/framework/`](../../../common/framework/) | Session state machines use framework leases |
| Cloud assembly, sign-in and binding | [`core/cloud/`](../../../core/cloud/), [`net/api/`](../../../net/api/) | `core/desk` retains examples and supporting logic |
| Hotspot and `192.168.6.1` page | [`net/beken/`](../../../net/beken/), [`net/web/setup.html`](../../../net/web/setup.html) | Router-client STA, SoftAP provisioning, and shared 3.0 setup page |
| Binding, discovery, HTTP, MQTT | [`net/discovery/`](../../../net/discovery/), [`net/signaling/`](../../../net/signaling/), [`core/cloud/`](../../../core/cloud/) | Cloud service interfaces and messaging, without media ownership |
| TiRTC, stream IDs, callbacks, recovery | [`net/rtc/tirtc/`](../../../net/rtc/tirtc/) | Sole repository location allowed to include TiRTC headers; transport only |
| Microphone, speaker, codecs, AEC | [`hal/beken/`](../../../hal/beken/), [`core/media/`](../../../core/media/) | Shared 3.0 media pipeline; audio and amp pins declared in `board.json` |
| Camera, H.264, video sending | [`hal/beken/`](../../../hal/beken/), [Camera checklist (Chinese)](CAMERA_HARDWARE_CHECKLIST.md) | DVP/H.264 adapted in the shared BK7258 project |
| Pages, touch areas, button intents | [`app/`](../../../app/), [`hal/drivers/`](../../../hal/drivers/) | Shared ST7789 and FT6336 drivers; business state stays in `core/` |
| Persistence, console, metrics, probes | [`port/beken/`](../../../port/beken/), [`probe-report.hardware.json`](probe-report.hardware.json) | EasyFlash and bus adapters live in `port/beken/`; hardware evidence stays here |
| Partitions, build environment, packaging | [`partitions/`](../../../firmware/beken/app/partitions/), [`tools/`](../../../firmware/beken/app/tools/) | Validate AP, CP, complete package, and Flash layout together |

### Display layout and font constraints

The board uses **320×240 landscape**, **`compact`** layout, and a **16-pixel** font for body text, buttons, settings, contacts, and dynamic captions. Firmware links only the selected size, with no different-size fallback for missing glyphs.

`font_size_px` in `product/interaction/profiles.json` determines size, not the chip type.

A new screen requires registered resolution, orientation, and layout, plus font, wrapping, and touch tests. Hardware IR/probes remain the hardware evidence; layout settings are not a substitute. See [Interaction profiles §1.3 (Chinese)](../../product/PRODUCT_INTERACTION_PROFILES.md#13-屏幕布局与字库约束).

### Recommended workflow

1. Identify product rules, BK platform adaptation, or board hardware as the proper layer.
2. Add a failing host regression test under `core/`, `hal/`, or `tools/tests/` before changing behavior.
3. Keep pin, bus, DMA, clock, power, and device-initialization changes in board/platform code; check `probe-report.hardware.json` and measurements.
4. Before UI, button, or flow changes, read [`PRODUCT_INTERACTION_PROFILES.md` (Chinese)](../../product/PRODUCT_INTERACTION_PROFILES.md). Room-assignment triggers follow its room-refresh section.
5. Run the checks and builds under Testing. Peripheral and media changes also require hardware validation; build success is insufficient.

See [`firmware/beken/app/README.md` (Chinese)](../../../firmware/beken/app/README.md) for shared BK7258 project details. Root [`ARCHITECTURE.md`](../../../ARCHITECTURE.en.md) explains layers, and [Testing](../../../tests/README.en.md) defines test requirements.

## Building

Prepare the toolchain, Python environment and SDK using the [shared project guide (Chinese)](../../../firmware/beken/app/README.md). From the repository root, check the target with `--dry-run` before building.

```bash
python3 tools/build.py --board lckfb-bk7258 --product products/companion/product.json --dry-run
python3 tools/build.py --board lckfb-bk7258 --product products/companion/product.json
```

Use `firmware/beken/app/build/lckfb-bk7258/companion/default/out/all-app.bin` and keep `ap.elf` and `cp.elf`. The script copies `ap.bin`, `cp.bin` and `app_pack.rbl` only if generated. None replaces the full image.

Board tables and headers are generated automatically from `board.json` and `product.json` via `tools/generate_3_0_config.py`.

The 3.0 firmware version comes from root `VERSION`; the 2.x regression baseline remains `2.1.6 / 127` per ADR 0003. See [Firmware versions and releases](../../../CONTRIBUTING.en.md#firmware-versions-and-releases).

## Testing

```bash
bash tools/check.sh
python3 tools/build.py --board lckfb-bk7258
```

Check display, touch, camera, AI, browser intercom and WeChat calls on hardware. Verify 8 kHz mono audio and echo cancellation. After each session check idle state, task and memory recovery, and absence of reboots.

## Troubleshooting

On a 3.0 build with the console enabled, send the first line at 115200 baud on the CP port. `ap_cmd` routes to the AP and `xt` forwards to XiaoTai. `ap_cmd xiaotai AT+HELP` is equivalent. Only use queries listed in the reply.

```text
ap_cmd xt AT+HELP
ap_cmd xt AT+VERSION
ap_cmd xt AT+NET
ap_cmd xt AT+CALL
```

If you only see CP help, check both prefixes. For missing commands, check the image and build options. The 3.0 aliases omit `ota-check` and `ota-status`. See the [serial guide](../../development/SERIAL_COMMANDS.en.md).

- H5 downlink silence: check stream 14 reception, A-law-to-PCM decoding, DAC writes, and amplifier GPIO.
- WeChat uplink silence: check platform acceptance for stream 0; persistent `rc=-40006` means uplink is not ready.
- Video disconnects: record TiRTC buffer use, actual bitrate, keyframes, and drops, not just Wi-Fi RSSI.
- For AI issues or self-interruption, check the negotiated 8 kHz audio, echo reference and previous session shutdown.

## Validation status and limitations

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) (build 1000) passed build and host checks. Hardware validation of the rebuilt release image is pending.

H5 live view/two-way audio, AI, and WeChat have historical hardware usage records limited to their firmware and tested scope. See [Validation (Chinese)](VALIDATION.md) for historical image identities and scope.

TODO: complete per-image acceptance, long-run duration, Flash JEDEC identification, PCB revision, and board photos. OTA, weak-network recovery, double-talk AEC, and long-duration group intercom need dedicated validation.

Do not commit credential-bearing raw logs or dated stability investigations. Record current findings in HIL records tied to firmware SHA-256.

### Serial time-server configuration

The following time-server and OTA instructions apply only to **legacy 2.x builds**. Check their own help first.

`ap_cmd ntp-show` displays the saved primary NTP override (fallback output states that the override may be missing, unreadable, or corrupt).
Use `ap_cmd ntp-set time.example.com` or `ap_cmd ntp-set 192.168.1.10` to save it;
`ap_cmd ntp-reset` restores the default.

Successful set/reset restarts the device
and interrupts active calls. A save failure does not restart it.

Accepts a DNS hostname or IPv4 address, up to 253 characters; no URL, port, path,
spaces or IPv6. NTP uses UDP/123. Existing backup servers remain available, so
this is a primary-server preference, not an exclusive time source.

Factory reset
clears the override. Confirm synchronization after reboot before testing calls.

Use decimal NTP IPv4 addresses without leading zeroes, such as `10.0.0.1`; `010.0.0.1` is rejected.

### OTA for 2.0.0

Install the full 2.0.0 image once over USB to initialize the staging partition. Subsequent updates use the board-specific OTA file. Keep the full image for USB recovery if installation fails.

### Historical records

Hardware validation was pending for rc.4.
