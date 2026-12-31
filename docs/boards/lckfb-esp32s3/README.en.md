# LCKFB ESP32-S3

Hardware checks, current status and acceptance steps for the dedicated native aquarium build are in [Native aquarium candidate (Chinese)](NATIVE_AQUARIUM.md).

[ESP32 and BK7258 serial commands](../../development/SERIAL_COMMANDS.en.md)

[Back to boards](../README.en.md) · [Firmware and release notes](../../downloads.en.md#lckfb-esp32s3)

[中文](README.md) · [English](README.en.md)

This guide covers the [2.x release](../../downloads.en.md#lckfb-esp32s3) and its standalone `lckfb-esp32s3` project. The browser options, `lckfb_esp32s3_xiaotai` name, controls and serial commands below apply to that project. See the release notes and the validation section for hardware results.

For 3.0 on the same PCB V1.0.1, use [`lckfb-szpi-esp32s3` (Chinese)](../lckfb-szpi-esp32s3/README.md) and the shared `xiaotai_app` project. Decide whether to keep settings before choosing a full image or an inactive-slot update.

## Flashing

### Flash with the browser

Connect the board’s Type-C port to the computer with a USB data cable. Close any serial monitor using this port.

Back up first. The full image overwrites saved Wi-Fi credentials, device binding and service-discovery settings in nonvolatile storage (NVS). After flashing, configure Wi-Fi and bind the device again.

1. Open the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) in desktop Chrome or Edge. Select **乐鑫 Espressif（ESP32 系列）**. Click **连接设备** and select the port. If needed, hold BOOT while cycling power, release it and reconnect. Confirm ESP32-S3.
2. For 2.x, select **小钛固件**, **立创实战派开发板 · ESP32-S3** and the matching `xiaotai` version. For a downloaded [release file](../../downloads.en.md#lckfb-esp32s3), use **本地 BIN** and select `v<release-version>_lckfb-esp32s3_merged.bin`.
3. Confirm the complete image starts at `0x0` and click **开始烧录** (start flashing). Keep the board connected until **烧录过程** (flash log) reports completion.
4. After reboot, open **串口日志** (serial log) at 115200 baud. Look for project name `lckfb_esp32s3_xiaotai` and compare the reported firmware version with the embedded version in the release notes.

![XiaoTai Web Flasher with lckfb-esp32s3 selected](../../images/flashing/xiaotai-lckfb-esp32s3.png)

Connector and download-mode details are in the [official board guide (Chinese)](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/beginner/introduction.html).

To verify the download, compare the BIN SHA-256 with the release notes. Use `Get-FileHash -Algorithm SHA256 "BIN-path"` on Windows, `sha256sum "BIN-path"` on Linux, or `shasum -a 256 "BIN-path"` on macOS.

## First use

Confirm the complete `_merged.bin` was flashed at `0x0` and the device rebooted, then configure Wi-Fi and bind.

### 1. Configure Wi-Fi

On first flashing, after `wifi-clear`, or when the saved network fails, the display shows “配置网络” (configure network) with the steps, and the device broadcasts an open `XiaoTai-XXXX` hotspot.

Connect a phone; “no internet” is expected.

If the setup page does not open, visit `http://192.168.6.1`, select a 2.4 GHz Wi-Fi network, enter its password, and submit. A reappearing hotspot means connection failed; check password and signal coverage.

Page behavior and wording follow [Product requirements 4.11 (Chinese)](../../product/PRODUCT_REQUIREMENTS.md#411-启动无网络与-ap-配网).

### 2. Bind the device

When binding is required, the device displays and reads out a 6-digit verification code. Restore the phone's internet connection, sign in to the [XiaoTai device page](https://xiaotai.chat/devices), and enter the code under Add device. Use a new code if it expires.

Successful binding opens the home screen; serial `status` should show the platform, MQTT messaging channel, and TiRTC real-time media SDK ready.

### 3. Try features and recover

Try an AI conversation, then open browser live view and two-way audio. With contacts available, try device or WeChat calls. Ending a session should return to the home screen. Development acceptance checks are in Testing.

To change networks or bind again, open **设备设置 → 重置设备** (Device settings → Reset device), confirm, then repeat setup and binding. Serial `wifi-clear` and `tirtc-clear` remain available for development/support; do not erase all Flash.

See the [firmware project guide (Chinese)](../../../firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/README.md) for diagnostic commands.

### AI audio recognition

The recognition-frame icon at the top of the home screen shows recognition status; tap to pause or resume local recognition. The server still controls recognition types and monthly quota. When idle, sound detection retains up to 5 seconds of pre-recording, records 10 more seconds, and uploads for analysis.

Recognition pauses during AI conversations, live view, and device/WeChat calls. At least 1 minute separates uploads and the next trigger. The screen shows recording, upload, analysis, and cooldown.

Result text scrolls twice before disappearing, and the analysis is spoken. “声音识别未开启或不可用” (audio recognition is disabled or unavailable) means server configuration disallows uploading; check the recognition switch, types, and quota.

See [Interaction profiles (Chinese)](../../product/PRODUCT_INTERACTION_PROFILES.md) for full behavior.

## Specifications

| Item | Details |
| --- | --- |
| Board ID | `lckfb-esp32s3` |
| Hardware revision | PCB V1.0.1 |
| Module | ESP32-S3-WROOM-1-N16R8 |
| Chip and platform | ESP32-S3 / ESP-IDF 6.1.1 |
| Storage | 16 MB Flash, 8 MB PSRAM |
| Display and touch | 320×240 display, capacitive touch |
| Audio | ES7210 capture, ES8311 playback, NS4150B amplifier, AEC |
| Camera | GC2145 on the tested board; firmware outputs MJPEG |
| Network | 2.4 GHz Wi-Fi |
| Features | H5 live view/two-way audio, AI conversation, AI audio recognition, device voice calls, WeChat calls (uplink-only video), display interaction |

The public model name is “立创·实战派 ESP32-S3” (LCKFB ESP32-S3), using Espressif module `ESP32-S3-WROOM-1-N16R8`. Match physical hardware using the SZPI ESP32-S3 AIROBOT and PCB V1.0.1 markings.

### Firmware configuration and layout

Serial `ep-show` displays the service-discovery base URL. `ep-set http://ep-open.tangeopen.com/pre` saves it and reboots, requesting `/pre/services`; `ep-reset` removes the override. TiRTC uses `tirtc-srv` from the `/services` response.

Factory reset removes the override; use `ep-reset` to restore only the default address.

### Display layout and font constraints

The board uses **320×240 landscape** and the **`compact`** variant layout. Body text, buttons, settings, contacts, and dynamic captions use a **16-pixel** font. Each firmware links only its selected size, with no fallback to another size for missing glyphs.

`font_size_px` in `product/interaction/profiles.json` sets the size; do not infer it from the chip.

A replacement screen requires registered resolution, orientation, and layout, plus checks for fonts, wrapping, and touch regions. Hardware IR/probe evidence still defines actual display hardware; layout configuration is not hardware proof.

See [Interaction profiles §1.3 (Chinese)](../../product/PRODUCT_INTERACTION_PROFILES.md#13-屏幕布局与字库约束).

## Audio and video parameters

All audio is mono, with 20 ms packets.

| Scenario | Direction and stream ID | Codec and sample rate | Packet or video parameters |
|---|---|---|---|
| AI conversation | Uplink/downlink: stream 1 | Uplink A-law / 16 kHz; downlink Opus / 16 kHz | 320 bytes uplink; variable Opus packet size |
| H5 two-way audio | Uplink 10; downlink 14 | A-law / 8 kHz both ways | 160 bytes per packet |
| Device and WeChat calls | Bidirectional audio | A-law / 8 kHz both ways | 160 bytes per packet |
| H5 live video | Uplink 11 | MJPEG | 320×240, target 8 fps, maximum frame 128 KiB |

Microphone and speaker-reference capture enter acoustic echo cancellation (AEC) at 16 kHz. AI uplink directly encodes the resulting 16 kHz PCM. H5 and voice calls still downsample to 8 kHz; AI downlink plays at 16 kHz. See the [Media contract (Chinese)](../../product/MEDIA_CONTRACT.md) for the full pipeline.

## Environment and dependencies

| Dependency | Pinned version or file | Source | SHA-256 |
| --- | --- | --- | --- |
| Host | Linux/WSL2, Git, Python 3 | [Git](https://git-scm.com/downloads), [Python](https://www.python.org/downloads/) | — |
| ESP-IDF | `v6.1.1`, commit `051e4c4eb20346e043cdd47bc388fde75ff8af63` | [Official repository](https://github.com/espressif/esp-idf/tree/051e4c4eb20346e043cdd47bc388fde75ff8af63) | — |
| C/C++ compiler | `xtensa-esp-elf-gcc 15.2.0`, build `esp-15.2.0_20251204` | [ESP-IDF tools manifest](https://github.com/espressif/esp-idf/blob/051e4c4eb20346e043cdd47bc388fde75ff8af63/tools/tools.json) | Installer verifies downloads against the manifest |
| TiRTC | 2.6.3, `libTiRTC.a` | — | `d6c6176aa845df1153e02ff043d4f640e8e73e823e15b267631e14e639d35fe9` |
| ESP-IDF components | ESP-SR 2.4.7, LVGL 8.3.11, `esp_codec_dev` 1.6.2, `esp32-camera` 2.1.7, `esp_jpeg` 1.3.2 | [Dependency lockfile](../../../firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/dependencies.lock) | — |
| Board components | ES7210, ES8311, touch and display components | — | — |

The dependency lockfile and TiRTC component manifest define the complete resolved versions.

## Schematics and hardware sources

| Material | Version or identifier | Link | SHA-256 | Status |
| --- | --- | --- | --- | --- |
| Official LCKFB product documentation | LCKFB ESP32-S3, module `ESP32-S3-WROOM-1-N16R8` | [Documentation (Chinese)](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/) | — | Available |
| LCKFB ESP32-S3 schematic | V1.0.1, design `ESP32-S3-V1_0_1 / XD-ESP32S3-V1_0_1` | [Official open hardware page (Chinese)](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/open-source-hardware/) | `5b3718f8caa136597fb9a48e44aa7fd1ebf0001be6dd1506492538fee600fa79` | Available |
| Camera tutorial | — | [Documentation (Chinese)](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/beginner/camera.html) | — | Available |
| ES7210 tutorial | — | [Documentation (Chinese)](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/beginner/audio-input-es7210.html) | — | Available |
| ES8311 tutorial | — | [Documentation (Chinese)](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/beginner/audio-output-es8311.html) | — | Available |
| ES7210, ES8311, NS4150B, ZTS6216, PCA9557 datasheets | — | | — | Not provided |

Schematic revisions and sources for hardware findings are recorded in the project's Hardware IR.

## Development

### Directory structure

Paths from the repository root:

```text
xiaotai/
├── boards/lckfb/esp32s3/              # Board identity, pins, display, buttons, buses
├── product/                                # Shared business state, protocols, tests
├── platforms/esp-idf/
│   ├── main/app_main.c                     # Shared ESP32-S3 startup
│   ├── components/                         # Runtime, UI, network, voice, TiRTC
│   └── third_party/tirtc/esp32s3/           # Shared S3 SDK
└── firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/
    ├── main/                               # Select shared entry and configure project
    ├── components/starter_media/           # GC2145, audio, JPEG adapters
    ├── components/starter_voice/           # Wake model and board voice settings
    ├── components/starter_product/         # UI and product resources
    ├── tools/                               # Project host-test entry points
    └── hardware-ir.json                    # Hardware facts and evidence grades
```

`build/` is generated output, not a source entry point. Update dependencies through `idf_component.yml` and the lockfile; do not edit downloaded `managed_components/` copies directly.

### Find code by task

| Task | Start here | Boundary |
| --- | --- | --- |
| Model, pins, buses, buttons, display initialization | `boards/lckfb/esp32s3/` | This board's hardware facts only |
| Startup and component composition | `platforms/esp-idf/main/app_main.c`, project `main/` | The manifest selects the adapter for the common entry point |
| H5, AI, device/WeChat state and priority | `product/src/`, `platforms/esp-idf/components/starter_runtime/` | Session rules remain host-testable |
| UI state, contacts, feedback | `platforms/esp-idf/components/starter_product/`, `product/interaction/` | Emit intents; do not independently own business state |
| Microphone, speaker, AEC, GC2145, JPEG | Project `components/starter_media/`, `platforms/esp-idf/components/starter_media_common/` | Pins and peripheral timing remain board-specific |
| Offline wake detection and models | Project `components/starter_voice/`, `platforms/esp-idf/components/starter_voice/` | Separate model files from runtime logic |
| Setup, binding, MQTT, configuration, serial commands | Relevant `platforms/esp-idf/components/` component | Board projects select/configure shared components |
| TiRTC, stream IDs, media transport | `platforms/esp-idf/components/starter_tirtc/`, `platforms/esp-idf/components/tirtc_sdk/` | Keep H5, device, and WeChat stream settings distinct |
| Regressions and build constraints | `product/tests/`, project `tools/`, `tools/tests/` | Add a failing case before changing behavior |

### Recommended workflow

1. Read root [`AGENTS.md` (Chinese)](../../../AGENTS.md), [`ARCHITECTURE.md`](../../../ARCHITECTURE.en.md), and [Testing](../../../tests/README.en.md) to identify the correct layer.
2. Before UI, button, or voice-interaction changes, read [Interaction profiles (Chinese)](../../product/PRODUCT_INTERACTION_PROFILES.md).
3. For hardware changes, check `hardware-ir.json` and the [Media contract (Chinese)](../../product/MEDIA_CONTRACT.md); do not infer exact parts or pins from similar boards.
4. Complete public interfaces and host tests, integrate board code, then validate on hardware as described below.

## Building

```bash
bash tools/setup_esp_idf.sh esp32s3
. tools/activate_esp_idf.sh
python3 tools/build.py --board lckfb-esp32s3
```

The project is `firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/`. Use its default `build/`; do not reuse a CMake cache copied from another path.

### Other flashing methods

#### Build and flash from source

Obtain the repository using [Building from source](../../../README.en.md#build-from-source) and install the required ESP-IDF. From the root:

```bash
. tools/activate_esp_idf.sh
python3 tools/build.py --board lckfb-esp32s3
cd firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai
idf.py -p <serial-port> flash monitor
```

Replace `<serial-port>` with the actual serial port. `idf.py` uses the project's manifest and addresses. Do not run `erase-flash` for ordinary upgrades. The command screenshot is an example, not evidence of execution on the current board:

![LCKFB ESP32-S3 build and flash commands](../../images/flashing/project-lckfb-esp32s3.png)

## Testing

```bash
bash tools/check.sh
bash firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/tools/run_host_tests.sh
python3 tools/build.py --board lckfb-esp32s3
```

On hardware, check display, touch, GC2145 camera, H5, AI, device calls, and WeChat VoIP. Audio checks include single-talk and double-talk, with AEC input, playback reference, first uplink packet, and resource release after sessions recorded.

## Troubleshooting

If the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) cannot connect to the board in Chrome or Edge, try these steps in order:

1. If the browser lists no serial port, try a USB data cable. A charge-only cable powers the board but cannot carry serial data.
2. Compare the ports before and after plugging in the board. On Windows, check **Ports (COM & LPT)** in Device Manager. On macOS, run `ls /dev/cu.*` in Terminal. If no new port appears, check the USB serial driver and install it if needed.
3. If the port is busy, close any terminal, IDE serial monitor or serial utility using it, then click **连接设备** (connect device) again.
4. If the connection fails, hold BOOT while cycling power, release BOOT and select the port again.

- Incorrect display/touch orientation: verify PCB V1.0.1, display size, and coordinate transforms; do not use another S3 board's settings.
- One-way H5 or WeChat silence: check stream IDs by direction, subscriptions, first-packet counts, and SDK return codes.
- AI interrupts itself: verify AEC uses actual playback reference and continuous 16 kHz PCM for capture and reference.
- Camera problems: match the physical sensor and startup probe (GC2145 or GC0308), then inspect JPEG collection and stream 11 logs.

## Validation status and limitations

Historical record: the user confirmed build.23 worked on hardware. This does not validate later versions. Its complete BIN SHA-256 is `14f5fdab44c30478efd4ef462026a7b863b427f76314b358c5b3a14616c3aa4b`. TODO: add itemized startup/media logs, single-talk/double-talk AEC metrics, and photos showing PCB revision clearly.

Board configuration and adapter are in `boards/lckfb/esp32s3/`; Hardware IR defines precise hardware facts.

### WeChat calls

The WeChat profile reports `up_video_mt=mjpeg` and `down_video_mt=none` for compatibility with older mini-programs.
During a connected WeChat video call, the device sends 320×240 MJPEG on stream 1 at a target of 8 fps
and drops incoming video frames. Bidirectional A-law / 8 kHz audio uses stream 0.

The device reports the source aspect ratio `aspect_ratio=1.3333333333` (4:3). WeChat rotates the device
feed 270° clockwise according to `camera_rotation=270` and scales it to fit according to `object_fit=contain`.

Home quick-call defaults to video, and WeChat contacts offer voice and video. Device calls use audio only.
Video and audio in outgoing and incoming WeChat calls, hanging up and redialing, and H5 handover still require hardware validation.

### Serial time-server configuration

`ntp-show` displays the saved primary NTP override (`default` means no override).
Use `ntp-set time.example.com` or `ntp-set 192.168.1.10` to save it;
`ntp-reset` restores the default.

Successful set/reset restarts the device
and interrupts active calls. A save failure does not restart it.

Accepts a DNS hostname or IPv4 address, up to 253 characters; no URL, port, path,
spaces or IPv6. NTP uses UDP/123. Existing backup servers remain available, so
this is a primary-server preference, not an exclusive time source.

Factory reset
clears the override. Confirm synchronization after reboot before testing calls.

### Serial recovery during startup failures

Recovery configuration commands open before media, UI, and networking initialization. They do not depend on
Wi-Fi connectivity, binding, time synchronization, authentication, or platform availability.

Use `wifi-set`, `wifi-clear`, `tirtc-clear`, `ntp-show/set/reset`, `ep-show/set/reset`, and `restart`
with the arguments documented for your board. Prefix BK commands with `ap_cmd`; enter ESP32 commands directly.

Until the local runtime is ready, `status` reports recovery mode; calls, media, and voice diagnostics return
`Local runtime not ready`. Follow the command's restart message after a successful configuration change.

A failed write must not report success or reboot the device.

This entry cannot repair an unavailable serial driver, a system hang, or damaged Flash. If storage initialization
fails, diagnostics and restart remain available, but saving configuration may fail.

Validate unconfigured Wi-Fi, an unbound device, unreachable NTP, authentication failure, media initialization failure,
and network reconnection.

In each case query, change, reboot, and verify persistence. Host fault injection does not
replace serial validation on hardware running the exact image.

Use decimal NTP IPv4 addresses without leading zeroes, such as `10.0.0.1`; `010.0.0.1` is rejected.

Successful `tirtc-set` / `tirtc-clear` blocks background binding writes until reboot; retry if storage is busy.
Credentials use one versioned record; the older three-key format can still be read. Old keys are retired before publishing a new identity.
Upgrading does not require rebinding.

After changing credentials, clear binding in the current firmware before downgrading to firmware without the new record format.
Rebind after downgrading to avoid loading stale legacy credentials.

Wi-Fi SSID and password are saved as one record, with legacy reads supported.
A failed save cannot combine a new SSID with an old password. A save attempt may migrate the format even if the final update fails;
downgrading to firmware without this format requires Wi-Fi setup again.

Volume, speaker/microphone mute, and other preferences also use one record with legacy reads supported.
After migration, older firmware uses its defaults; check sound and mute settings again.

After `wifi-set` / `wifi-clear` succeeds, background provisioning cannot overwrite that recovery before restart.
If the portal saves configuration but cannot schedule a restart, it asks for a manual restart.
Run `restart` or power-cycle the device.

Factory reset blocks background configuration writes. Retry later if storage is busy or clearing fails.

If asynchronous TiRTC startup exceeds 30 seconds, recovery commands remain available while business commands are disabled.
Inspect or update configuration, then run `restart`. The firmware does not repeatedly initialize an SDK whose lifecycle state is unknown.

### Updating to 2.0.0

Install the full 2.0.0 package over USB once. Subsequent online updates use the application BIN. The initial layout is otadata 0x10000, ota_0 0x20000, ota_1 0x720000 (0x700000 each).

A new OTA image is confirmed after the device is online and the platform accepts its profile. Power-loss and rollback testing on hardware is pending.
