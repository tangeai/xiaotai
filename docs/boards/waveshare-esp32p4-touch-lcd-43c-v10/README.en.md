# Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3

[3.0 AT quick reference](AT.md) · [Legacy serial commands](../../development/SERIAL_COMMANDS.en.md)

[Back to boards](../README.en.md) · [Firmware and release notes](../../downloads.en.md#waveshare-esp32p4-touch-lcd-43c-v10)

[中文](README.md) · [English](README.en.md)

Board ID: `waveshare-esp32p4-touch-lcd-43c-v10`. This guide uses release candidate [v3.0.0-rc.3](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.3), not the stable image on the downloads page.

## Flashing

### Flash with the browser

Plug a USB data cable into the Type-C port marked **USB TO UART**. Close any serial monitor using this port.

The full image overwrites saved Wi-Fi credentials, device binding and service-discovery settings in NVS. After flashing, configure Wi-Fi and bind the device again.

1. Open the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) in desktop Chrome or Edge. Under **芯片平台** (chip platform), select **乐鑫 Espressif（ESP32 系列）**. Click **连接设备** (connect device) and select the board’s serial port in the browser prompt. If the connection fails, hold BOOT, press RESET, then release BOOT. Check that the tool detects ESP32-P4. If it shows ESP32-C6, check the connection.
2. Select **本地 BIN** (local BIN) and open `v3.0.0-rc.3_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin`.
3. Confirm the complete image starts at `0x0` and click **开始烧录** (start flashing). Keep the board connected until **烧录过程** (flash log) reports completion.
4. Open **串口日志** (serial log) at 115200 baud. On first boot, `xiaotai_c6_factory_updater` runs from `factory` before the board reboots into `xiaotai_app` in `ota_0`. **Do not disconnect power, unplug USB or reset the board during the update.**

![XiaoTai Web Flasher with waveshare-esp32p4-touch-lcd-43c-v10 selected](../../images/flashing/xiaotai-waveshare-esp32p4-touch-lcd-43c-v10.png)

Connector and download-mode details are in the [official board guide](https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-4.3/).

Compare its SHA-256 with the release notes. Use `Get-FileHash -Algorithm SHA256 "BIN-path"` on Windows, `sha256sum "BIN-path"` on Linux, or `shasum -a 256 "BIN-path"` on macOS.

## First use

> **Wait with power connected.** After flashing the full image at `0x0`, the P4 checks the C6 firmware and updates it if needed. The UI and AT console may not be ready yet. Wait for `xiaotai_app`, then check the board ID and embedded version with `AT+VERSION` before provisioning. The project name alone does not identify the board.

### 1. Configure Wi-Fi

On first flashing, after clearing Wi-Fi, or when the saved network fails, the display shows setup guidance and broadcasts an open `XiaoTai-XXXX` hotspot. Connect a phone; “no internet” is normal. If no page opens, visit `http://192.168.6.1`, choose 2.4 GHz Wi-Fi, enter the password, and submit.

If the hotspot returns, check password, coverage, and ESP-Hosted, the P4/C6 networking system. Setup behavior and wording follow [Product requirements 4.11 (Chinese)](../../product/PRODUCT_REQUIREMENTS.md#411-启动无网络与-ap-配网), rather than a separate board-specific definition.

### 2. Bind the device

When binding is required, the display shows a 6-digit code and QR code. Restore the phone's internet connection, scan the QR code or open the [XiaoTai device page](https://xiaotai.chat/devices), and enter the code under Add device. Use a refreshed code if expired.

Binding succeeds only when the device reaches the home screen/online state.

### 3. Try features and recover

Try AI, then browser live view and two-way audio. With contacts available, try device or WeChat calls. Ending a session should return to the home screen. Development acceptance checks are under Testing.

If setup will not open, confirm the phone remains on the device hotspot. If no binding code appears, check IP address, system time, and service discovery. To change networks or rebind, open Device settings → Reset device, confirm, then repeat setup and binding. Do not erase the whole Flash.

## Other flashing methods

### Build and flash from source

Follow [Building from source](../../../README.en.md#build-from-source) to obtain the repository and install this board's ESP-IDF.

From the repository root, fetch the official ESP32-P4 TiRTC archive (stored in gitignored `tirtc-sdk/esp32p4-idf6.1` and auto-detected by `tools/build.py`, or override via `--tirtc-dir <path>`), then build and flash:

```bash
python3 tools/tirtc_sources.py fetch esp32p4-idf6.1
. tools/activate_esp_idf.sh
python3 tools/build.py --board waveshare-esp32p4-touch-lcd-43c-v10 --out <build-output-dir>
idf.py -C <build-output-dir>/project -B <build-output-dir>/build -p <serial-port> flash monitor
```

The 3.0 `factory-dual-ota` layout places `xiaotai_app.bin` in `ota_0` (`0x200000`), with `ota_1` at `0x930000`. For a development build without an updater, a full flash preserves `factory` (`0x10000`) and initializes `otadata` to boot `ota_0`.

Release builds require a C6 updater via `--factory-updater <path-to-c6-updater.img>` or `factory/c6-updater.img` in the board directory. A full flash then writes the updater to `factory`.

Replace `<serial-port>` with the actual port. `idf.py` uses the project manifest and correct addresses. Ordinary upgrades do not use `erase-flash`. The screenshot is an example, not proof of execution on current hardware:

![Waveshare P4 build and flash commands](../../images/flashing/project-waveshare-esp32p4-touch-lcd-43c-v10.png)

## Specifications

| Item | Details |
| --- | --- |
| Board ID | `waveshare-esp32p4-touch-lcd-43c-v10` |
| Chip and platform | ESP32-P4 / ESP-IDF 6.1.1 |
| Storage | 32 MB Flash, 32 MB PSRAM |
| Display and touch | 4.3-inch 800×480 landscape layout, ST7701 DSI, GT911 |
| Audio | ES7210 capture, ES8311 playback, AEC |
| Camera | OV5647 MIPI-CSI |
| Network | ESP32-C6 + ESP-Hosted/SDIO |
| Features | H5, AI, device calls, WeChat VoIP, display and touch interaction |

Match the full model, product number 33875, and PCB V1.0 markings. Use only configuration and firmware for `waveshare-esp32p4-touch-lcd-43c-v10`.

## Audio and video parameters

The ES7210 captures audio, the ES8311 handles playback and the OV5647 captures video.
800×480 is the display resolution, not the uplink resolution. See the [media contract](../../product/MEDIA_CONTRACT.md)
for sample rates, codecs and video settings. Measure actual frame rates and bit rates at both ends.

## Firmware configuration and layout

For 3.0, see [Build and flash from source](#build-and-flash-from-source). The [application validation package (Chinese)](../../../firmware/esp-idf/common/chips/README.md#单板构建与验证包) does not contain the factory updater.

## Display layout and font constraints

The 3.0 [companion product](../../../products/companion/product.json) selects **`lcd480` for this 800×480 landscape screen**. The theme name is not the screen width. Recheck fonts, wrapping and touch targets after changing displays.

## Environment and dependencies

| Dependency | Pinned version or file | Source | SHA-256 |
| --- | --- | --- | --- |
| Host | Linux/WSL2, Git, Python 3 | [Git](https://git-scm.com/downloads), [Python](https://www.python.org/downloads/) | — |
| ESP-IDF | `v6.1.1`, commit `051e4c4eb20346e043cdd47bc388fde75ff8af63` | [Official repository](https://github.com/espressif/esp-idf/tree/051e4c4eb20346e043cdd47bc388fde75ff8af63) | — |
| C/C++ compiler | `riscv32-esp-elf-gcc 15.2.0`, build `esp-15.2.0_20251204` | [ESP-IDF tools manifest](https://github.com/espressif/esp-idf/blob/051e4c4eb20346e043cdd47bc388fde75ff8af63/tools/tools.json) | Installer checks downloads against manifest |
| TiRTC (3.0) | 2.6.3, `lib/libTiRTC.a` | `esp32p4-idf6.1` in the [official source manifest](../../../net/rtc/sources.json) | `b2340c660f902667acebda28b0f9216f7ae4482ca7f1d8019b14e8b6bbd2fff5` |
| ESP-IDF components (3.0) | `esp_wifi_remote` 1.6.5, `esp_hosted` 3.0.7 | [P4 dependencies](../../../firmware/esp-idf/common/chips/esp32p4/main/idf_component.yml) | [Lockfile](../../../firmware/esp-idf/common/chips/esp32p4/dependencies.lock) |

The [manifest](../../../boards/waveshare/esp32p4-touch-lcd-43c/board.json) specifies ESP-Hosted protocol 3.0.7. The C6 runs `xiaotai_c6_cp`, a separate project from the P4 factory updater.

If the SHA-256 of `libTiRTC.a` is `6e3f319e83681be976d3bbb626f3a394878b6161af3a99be8a54f2011059523d`,
it is the legacy rev < 3 library, not the 3.0 dependency above. Fetch the library again as described in the source build steps.

## Schematics and hardware sources

| Material | Version or identifier | Link | SHA-256 | Status |
| --- | --- | --- | --- | --- |
| Official Waveshare product documentation | SKU 33874/33875 | [Documentation](https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-4.3/) | — | Available |
| Official resources page | — | [Resources](https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-4.3/Resources-And-Documents/) | — | Available |
| ESP32-P4-WIFI6-Touch-LCD-4.3 schematic | Physical PCB V1.0 | [PDF](https://www.waveshare.net/w/upload/b/b8/ESP32-P4-WIFI6-Touch-LCD-4.3-schematic.pdf) | `3697baa3ded0089446baf09705f437d13cf0324874031ccc57fd9b72cd9dfe53` | Available |
| Official reference repository | Checked commit `74d1a81` | [GitHub](https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-4.3), [Gitee](https://gitee.com/waveshare/esp32-p4-wifi6-touch-lcd-4.3) | — | Available |

Hardware IR records the schematic's physical revision, BSP version, and measured differences.

## Development

### Directory structure

Paths from the repository root:

```text
xiaotai/
├── boards/waveshare/esp32p4-touch-lcd-43c/ # Declarative board manifest (board.json) and wiring facts
├── products/companion/                     # Product capabilities, interaction, and layout (product.json)
├── app/, core/, common/, net/              # Cross-chip UI, business logic, framework, and cloud services
├── hal/, port/                             # Logical peripherals, drivers (ST7701/GT911/ES7210/ES8311), chip port
└── firmware/esp-idf/app/                   # Shared ESP-IDF entry project and factory-dual-ota flash rules
```

Build outputs are staged outside the source tree in the `--out` directory by `tools/build.py` (via `tools/build_3_0.py`). Capture, codec, and display diagnostic records live in [Media diagnostics (Chinese)](../../development/MEDIA_PIPELINE_DIAGNOSTICS.md).

The [Media contract (Chinese)](../../product/MEDIA_CONTRACT.md) defines user-facing parameters. Outstanding hardware checks are in [Board issues (Chinese)](../ISSUES_AND_REQUIREMENTS.md); [`hardware-ir.json`](hardware-ir.json) records pins, peripherals, and evidence grades.

### Find code by task

| Task | Start here | Boundary |
| --- | --- | --- |
| Model, pins, partition layout, keys | `boards/waveshare/esp32p4-touch-lcd-43c/board.json` | Hardware facts specific to this PCB/peripheral combination |
| Shared build and board codegen | `tools/build.py`, `tools/build_3_0.py`, `tools/generate_3_0_config.py` | Validates manifests and generates board tables and SDK defaults |
| H5, AI, device/WeChat state and priority | `core/`, `common/` | Pure C state machines and resource arbitration, chip-agnostic |
| Display, touch, audio, camera, Hosted | `hal/drivers/`, `port/esp-idf/` | ST7701, GT911, ES8311/ES7210, OV5647 CSI, and C6 SDIO |
| Shared entry and `factory-dual-ota` flash | `firmware/esp-idf/app/` | Writes app to `ota_0 (0x200000)` and preserves `factory (0x10000)` |
| Regressions and build constraints | `tests/`, `tools/tests/` | Add a failing case before changing behavior |

### Recommended workflow

1. Read root [`AGENTS.md` (Chinese)](../../../AGENTS.md), [`ARCHITECTURE.md`](../../../ARCHITECTURE.en.md), and [Testing](../../../tests/README.en.md); identify product, business, driver, or board scope.
2. Update hardware wiring in `boards/waveshare/esp32p4-touch-lcd-43c/board.json` and run `python3 tools/build.py --validate`.
3. Add or update host tests before modifying implementation or rebuilding firmware.
4. Run the tests below, then verify bidirectional media, session exclusion, and resource release on hardware.

## Building

```bash
bash tools/setup_esp_idf.sh esp32p4
python3 tools/tirtc_sources.py fetch esp32p4-idf6.1
. tools/activate_esp_idf.sh
python3 tools/build.py --board waveshare-esp32p4-touch-lcd-43c-v10 --out <build-output-dir>
```

Shared project entry: `firmware/esp-idf/app/`. To include an externally prepared C6 updater image, pass `--factory-updater <path-to-c6-updater.img>` and verify `flash_args` targets `0x200000` for `xiaotai_app.bin`.

## Testing

```bash
bash tools/check.sh
python3 tools/build.py --board waveshare-esp32p4-touch-lcd-43c-v10
```

On hardware, cover display/touch orientation, C6 networking, camera keyframes, H5, AI, device calls, and WeChat VoIP. Record actual frame rates, bitrates, drops, first packets, AEC reference underruns, and session release separately for audio/video.

## Troubleshooting

- Offline: check `AT+NET`, then query the C6 with `AT+COMPANION LIVE`. If the query fails, inspect SDIO and ESP-Hosted startup logs. If `xiaotai_c6_cp` responds but the link drops, check connection attempts, address acquisition and losses with `AT+NET DIAG`.
- Reboots after OTA: only pending images schedule `ota_confirm`. Look for `confirmed valid` under `xiaotai_app`. For `confirm failed`, `ota confirm task create failed` or `requesting rollback`, retain the partition, error code and preceding startup logs. A normal boot need not log confirmation.
- Incorrect video orientation or aspect ratio: record the service, stream direction, capture orientation and displayed orientation separately.
- One-way silence: check feature type, audio stream ID, subscriptions, and first-packet statistics. WeChat audio uses stream 0.
- Problems after session exit: check rejection of old-generation callbacks and camera/audio resource release.

## Validation status and limitations

Button mapping awaits verification across PCB batches. Check the actual board. Hardware results apply only to the image and scope in the corresponding release notes. Host tests and manifests do not establish hardware acceptance.
