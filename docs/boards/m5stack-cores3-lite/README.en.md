# M5Stack CoreS3-Lite

[3.0 AT commands and USB backup (Chinese)](AT.md) · [ESP32 and BK7258 serial commands](../../development/SERIAL_COMMANDS.en.md)

[Back to boards](../README.en.md) · [Firmware and release notes](../../downloads.en.md#sha-256)

[中文](README.md) · [English](README.en.md)

Board ID: `m5stack-cores3-lite`. For the 3.0 release see [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0). The 2.x image is archived separately.

Short-phrase recognition, AI interruption and double-talk still need regression testing. See [Validation status and limitations](#validation-status-and-limitations).

## Flashing

| File | Bytes | SHA-256 |
|---|---:|---|
| [v3.0.0_m5stack-cores3-lite_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_m5stack-cores3-lite_merged.bin) | 6,032,544 | `ae7320c9d63b1a523021e37f503e041a27f825e3b07f6c050c494d0a83e1e0ca` |

Before installation, compare the file digest with [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt). Stop on any mismatch.

### Confirm the board

This project supports **CoreS3-Lite K128-Lite / ILI9342C** only. The download page provides one complete image; there is no display choice or build configuration for other panels.

USB `0x303a:0x1001` is not a unique board ID. Match the label and unplug/reconnect to identify the port.
Check Quad PSRAM and AW9523, not the LCKFB S3 with Octal PSRAM and PCA9557.
FT6336U uses the FT5x06 driver family in the board manifest. [Back up NVS before flashing (Chinese)](AT.md#usb).

### Flash with the browser

Connect the Type-C port with a USB data cable. Hold the bottom reset button for about 3 seconds and release it when the green LED lights up. The board enters download mode when the LED goes out. Close any serial monitor using this port.

Back up first. Compare SHA-256 with `v3.0.0_SHA256SUMS.txt` on the [release page](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0). Stop on a mismatch. Flash the merged BIN at `0x0` with esptool or the browser's local BIN mode below. It overwrites nonvolatile storage (NVS). Set up Wi-Fi and bind again.

1. Open the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) in desktop Chrome or Edge. Under **芯片平台** (chip platform), select **乐鑫 Espressif（ESP32 系列）**. Click **连接设备** (connect device) and select the board’s serial port in the browser prompt. Check that the tool detects ESP32-S3.
2. For 3.0 choose **本地 BIN** (local BIN) and open `v3.0.0_m5stack-cores3-lite_merged.bin` from the release, not the 2.x file `v2.1.6_m5stack-cores3-lite_ili9342c_merged.bin`.
3. Confirm the complete image starts at `0x0` and click **开始烧录** (start flashing). Keep the board connected until **烧录过程** (flash log) reports completion.
4. At 115200 baud check `xiaotai_app`, then check `AT+HELP` and use `AT+VERSION` if listed to verify board ID and embedded version `3.0.0`. The project name alone is shared.

![XiaoTai Web Flasher with m5stack-cores3-lite selected](../../images/flashing/xiaotai-m5stack-cores3-lite.png)

Connector and download-mode details are in the [official guide](https://docs.m5stack.com/en/core/CoreS3-Lite).

Compare its SHA-256 with the release notes. Use `Get-FileHash -Algorithm SHA256 "BIN-path"` on Windows, `sha256sum "BIN-path"` on Linux, or `shasum -a 256 "BIN-path"` on macOS.

## First use

Confirm the complete `_merged.bin` was flashed at `0x0` and the device rebooted, then configure Wi-Fi and bind.

When the setup hotspot is ready, the device plays a local voice prompt. Scan a QR code only after connecting to Wi-Fi, for device binding or contact authorization. See [First use](../../../README.en.md#first-use).

1. **Wi-Fi**. When prompted, join the open `XiaoTai-` hotspot on a phone or computer. Ignore the offline warning. On the setup page, select a 2.4 GHz network and submit its password. If needed, open `http://192.168.6.1`. If the hotspot reappears, check the password and signal.
2. **Binding**. When the six-digit code appears, reconnect to the internet and sign in or register on the [XiaoTai device page](https://xiaotai.chat/devices). Enter the current code under Add device. Check that the board shows its home screen and appears in your device list.
3. **Try features and recover:** use the touch menu for AI, contacts, group intercom, and settings. To change network or rebind, confirm Reset device in settings, then set up and bind again. Do not erase the entire Flash.

Wi-Fi and binding credentials are stored in NVS; source code contains no account or password.

## Specifications

| Item | Configuration |
|---|---|
| Chip / framework | ESP32-S3 / **ESP-IDF v6.1.1** |
| Storage | 16 MB Flash / 8 MB Quad PSRAM, configured at 80 MHz |
| Display / touch | 320×240 ILI9342C / FT6336U |
| Camera | GC0308 with onboard 24 MHz clock |
| Audio | ES7210 dual-microphone input and electrical playback reference; AW88298 + 1 W speaker |
| Power | AXP2101 + AW9523B, 200 mAh battery (official rating, capacity unmeasured) |
| Interaction | `touch-full` / `compact`, 16-pixel Chinese font |

## Audio and video parameters

The 3.0 network default is mono G.711 A-law (PCMA, `alaw`) at 8 kHz. AI uses this format both ways by default. Requests specify `g711a`. Responses also accept `alaw`. Check the hardware and network rates separately.

### Historical records

rc.4 uses 24 dB ES7210 microphone gain and keeps acoustic echo cancellation (AEC) state in internal SRAM. Test speech alone, playback alone and double-talk. Listen for clipped word beginnings. Check GC0308 orientation and frame rate at the receiver.

The phone icon opens authorization guidance, details or the contact list for zero, one or multiple contacts. Choose available voice or video actions from details. GPIO0 is an audio clock and cannot serve as a shortcut.

Hardware capture and playback stay at 16 kHz. I2S0 four-slot TDM RX and two-slot standard I2S TX are created together, sharing 64fs BCLK and 256fs MCLK; AW88298 BCLK configuration is read back after writing.

Following Espressif's CoreS3 BSP, AW88298 uses 15 dB PA gain compensation for correct volume attenuation mapping. The same setting may sound quieter than early adaptations; sound quality and double-talk still need hardware confirmation.

The first two ES7210 wire slots are MIC1 speech and MIC3 electrical speaker reference. Board code packs them as MR for shared ESP-SR AEC. Schematics prove wiring only; echo performance, clipping, double-talk, and acoustic delay require measurement.

See the [audio review (Chinese)](../../../boards/m5stack/cores3-lite/OFFICIAL_AUDIO_REVIEW.md) for official-source checks, gain quantization, and evidence limits.

On 2.x firmware, if continuous conversation requires repetition or is hard to interrupt during playback, run `voice-diag 30` then `status` to capture playback, clipping, uplink, and I2S overflow in the same window. See [capture diagnostics (Chinese)](../../development/MEDIA_PIPELINE_DIAGNOSTICS.md#cores3-持续对话采音观测).

These commands read statistics without changing audio settings.

Check AI defaults in `core/live/src/live_session_internal.h` and negotiation fields in `net/api/src/cloud_ai_wire.c`.

## Environment and dependencies

The application toolchain is **ESP-IDF v6.1.1**, commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`. Run `. tools/activate_esp_idf.sh` from the root and verify `idf.py -C firmware/esp-idf/app --version`. Install missing tools with `bash tools/setup_esp_idf.sh esp32s3`. Application components pin the same version.

The legacy project's TiRTC SDK 2.6.3 comes from shared `platforms/esp-idf/third_party/tirtc/esp32s3` and follows its ABI build contract.

Legacy dependencies include LVGL 8.3.11, esp_lvgl_port 2.7.2, esp32-camera 2.1.7, esp-sr 2.4.7, esp_audio_codec 2.4.0, and esp_lcd_ili9341 2.1.0. `dependencies.lock` records resolved versions and hashes.

Builds do not read `.references` or user-supplied old projects.

## Schematics and hardware sources

Official page: [CoreS3-Lite (Chinese)](https://docs.m5stack.com/zh_CN/core/CoreS3-Lite).

For [schematic v1.0](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/490/Sch_M5_CoreS3_v1.0.pdf), datasheets, BSP, and download SHA-256, see [Sources and reference decisions (Chinese)](../../../boards/m5stack/cores3-lite/SOURCES.md).

The current official page's audio GPIO13/14 directions conflict with the schematic. Implementation uses RX14/TX13, matching the schematic and official BSP. Both C and E panels exist; identify physical hardware before selecting firmware.

## Development

For 3.0, see [Build and flash from source](#build-and-flash-from-source).

In `boards/m5stack/cores3-lite/`, `board.json` describes wiring and device selection. `board_hooks.c` controls power sequencing, the backlight and camera power.
Audio, camera, display and touch use the shared drivers in `hal/drivers/`. `hardware-ir.json` stores sources, pins and evidence grades.

The old `m5stack-cores3-se-xiaotai` supplies reference power sequencing, codec initialization, AW88298 clock readback, and ILI9342C/FT6336 initialization because sources confirmed matching parts/wiring. Its business state machine, UI, AGC, and ISR queues were not ported.

See [Reference notes (Chinese)](../../../boards/m5stack/cores3-lite/SOURCES.md) for files and reasons.

GPIO0 is audio MCLK, not a product button. Power/RST retains hardware functions; touch emits business intents. Only MQTT notifications and entry to the group-intercom page refresh room assignment; no startup or periodic queries are added.

In 3.0, `wiring.devices.display` in `board.json` mirrors both axes for the display and touch, rotating native landscape by 180° with the camera at the top.

## Building

For 3.0, use the [shared project commands](#build-and-flash-from-source). The version comes from the repository's `VERSION` file. See [build receipts and application validation packages (Chinese)](../../../firmware/esp-idf/common/chips/README.md#单板构建与验证包).

The standalone project was removed in 3.0. ILI9342C is the panel model, not a build variant.

### Other flashing methods

#### Build and flash from source

3.0 uses the [board manifest](../../../boards/m5stack/cores3-lite/board.json), board hooks and the shared `firmware/esp-idf/app` project.

From the repository root, fetch the official TiRTC component and build in a new or empty output directory:

```bash
. tools/activate_esp_idf.sh
python3 tools/tirtc_sources.py fetch esp32s3-idf6.1
python3 tools/build.py --board m5stack-cores3-lite --out output/cores3
```

The only 3.0 variant is `default`, with a fixed ILI9342C panel and the LVGL XiaoTai UI. The application and symbols are `output/cores3/build/xiaotai_app.bin` and `xiaotai_app.elf`.

To retain settings, read the partition table and `otadata` and check `output/cores3/build/flasher_args.json`. The `legacy-dual-ota` slots start at `0x20000` and `0x720000`.

Use `tools/firmware/app_only_flash.py` to check the inactive slot. Verify the app write before updating boot data. Stop if the active slot is unclear.

## Testing

```bash
python3 tools/tests/test_cores3_board.py
python3 tools/tests/test_cores3_memory_config.py
python3 tools/tests/test_s3_display_geometry.py
python3 tools/build.py --validate
python3 -m unittest discover -s tools/tests -v
bash tools/check.sh
```

Host tests cover variants/versions, real power-interface bit preservation and failure propagation, microphone/reference slot packing, both panel command sets, and GPIO0 exclusivity.

The 3.0 PSRAM tests check generated Quad defaults and rejection of nonempty output directories, not the old CMake checks of effective settings.

Shared S3 regressions cover existing sessions, audio, playback tails, and UI. Code reuse does not establish this board's network or acoustic validation.

## Troubleshooting

`octal_psram: PSRAM chip is not connected, or wrong PSRAM line mode` followed by `Failed to init external RAM` means external RAM failed before `app_main`. Check effective `CONFIG_SPIRAM_MODE_QUAD=y` and disabled Octal. RST or network reset cannot fix the flashed bus mode; rebuild and flash.

Keep PSRAM initialization and memory testing enabled rather than ignoring errors.

For a dark screen, check the ILI9342C panel, PMIC backlight and LCD reset, then check the SPI bus. Do not use the Lichuang board's `GPIO42` backlight setting.

For partial output, follow the UI queries in the [AT guide (Chinese)](AT.md). Check the page, 320×240 resolution, refreshes and errors. Then inspect the display and test touch input.

For touch, check I²C0 SDA12/SCL11 and address 0x38; native landscape coordinates are not swapped. For camera initialization, check GC0308 PID, external clock, and AW9523/AXP power; do not silently substitute another model.

For silence, check RX14/TX13, codec addresses, and AW88298 register 0x06 64fs readback, then test speech-only, speaker-only, and double-talk slots. GPIO0 must not be a button input.

## Validation status and limitations

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) (build 1000) passed build and host checks. Hardware validation of the rebuilt release image is pending.

### Historical records

rc.4 was built and awaits hardware validation. Results of 15/15 and 3/3 on `49eda131` apply only to that earlier commit. Repeat touch, short-phrase, double-talk and cold-boot tests on the exact image.

See [release records (Chinese)](FREEZE.md) and [hardware records (Chinese)](../../../boards/m5stack/cores3-lite/VALIDATION.md) for earlier builds.

- Capture, AI interruption, and double-talk need ongoing testing. Unstable recognition of the short Chinese phrase “好的” and possible loss of initial speech remain unresolved.
- This version does not offer experimental recording export to TF cards. For serial diagnostics on 3.0, use `AT+STATUS`. Both `voice-diag` and `face-animation` are available only on 2.x firmware. Version 3.0 does not register the underlying wake-monitor handler required by `voice-diag`.
- AEC and UI processing headroom during playback remains tight. Weak networks, repeated switching, and long runs need continued regression. See [Audio performance review (Chinese)](AUDIO_PERFORMANCE_REVIEW.md).
- SD card, IMU, magnetometer, proximity sensor, and RTC are not integrated into XiaoTai features.

### 3.0 OTA

See [Flashing](#flashing) for the full image. Over-the-air (OTA) updates default to off. This board is outside the cloud OTA list in `tools/build_3_0.py`. Dual slots allow compatible development writes and trial boots. Slot switching, power loss and rollback await hardware testing.

### 2.x reference only

For 3.0 use [AT commands (Chinese)](AT.md) instead of the legacy procedures below.

#### Serial time-server configuration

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

#### Serial recovery during startup failures

Recovery configuration commands open before media, UI, and networking initialization. They do not depend on
Wi-Fi connectivity, binding, time synchronization, authentication, or platform availability.

Use `wifi-set`, `wifi-clear`, `tirtc-clear`, `ntp-show/set/reset`, `ep-show/set/reset`, and `restart`
directly in the 2.x terminal on this board. Check `help` for names and arguments first.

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
Credentials use a versioned record, with legacy reads supported. Old keys are retired before publishing a new identity.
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

#### Updating to 2.0.0

Install the full 2.0.0 package over USB once. Subsequent online updates use the application BIN. The initial layout is otadata 0x10000, ota_0 0x20000, ota_1 0x720000 (0x700000 each). A new OTA image is confirmed after the platform accepts the device profile. Hardware rollback testing is pending.
