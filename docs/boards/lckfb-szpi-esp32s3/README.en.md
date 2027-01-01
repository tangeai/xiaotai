# LCKFB ShiZhanPai ESP32-S3 · 3.0 Shared Project

[3.0 AT commands and USB backup](AT.md) · [ESP32 and BK7258 serial commands](../../development/SERIAL_COMMANDS.en.md)

[Back to boards](../README.en.md) · [Firmware and release notes](../../downloads.en.md#sha-256)

[中文](README.md) · [English](README.en.md)

Board ID: `lckfb-szpi-esp32s3` (`xiaotai_app`), for PCB V1.0.1. See
[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) for the stable release.
The [2.x stable build `lckfb-esp32s3`](../lckfb-esp32s3/README.en.md) uses a separate project; do not mix artifacts.

## Flashing

| File | Bytes | SHA-256 |
|---|---:|---|
| [v3.0.0_lckfb-szpi-esp32s3_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_lckfb-szpi-esp32s3_merged.bin) | 6,038,816 | `8807144b788b7c7bcff82da2931e3ac288f667052e566bc5e4faddb09cd2a669` |

Before installation, compare the file digest with [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt). Stop on any mismatch.

### Confirm the board (USB anti-cross-flash & MAC check)

> **Warning: prevent cross-flashing.** ESP32-S3 native USB Serial/JTAG (`0x303a:0x1001`) is not a unique board ID.
> When multiple ESP32-S3 boards are connected, verify the silkscreen (`SZPI ESP32-S3` / `PCB V1.0.1`),
> unplug and replug to confirm the port, and check the chip MAC with `esptool read-mac`.

This board uses **Octal PSRAM (8 MiB) + PCA9557 (0x19)**. Never cross-flash **M5Stack CoreS3-Lite (Quad PSRAM + AW9523)**
images, or external RAM initialization and peripherals will fail.

On macOS, select the matching `/dev/cu.*` device and disable automatic DTR/RTS toggling in your serial monitor
so opening the port does not reset the board or enter download mode unexpectedly.

### Full-chip installation (esptool & Web Flasher)

Download `v3.0.0_lckfb-szpi-esp32s3_merged.bin` from the
[v3.0.0 release page](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) and verify its SHA-256 against
`v3.0.0_SHA256SUMS.txt`.

Use `Get-FileHash -Algorithm SHA256` on Windows, `sha256sum` on Linux, or `shasum -a 256` on macOS. Stop on any mismatch.

**Flashing a merged image at `0x0` overwrites NVS (Wi-Fi credentials and device binding).**
Close all serial monitors and back up the partition table (`0x8000`, 4 KiB), NVS (`0x9000`, 24 KiB),
and `otadata` (`0x10000`, 8 KiB) to a private folder outside the repository first. See [USB backup](AT.md#usb).

```sh
# 1. Verify chip MAC and back up partition table, NVS, and otadata (legacy-dual-ota layout only)
python3 -m esptool --chip esp32s3 -p <PORT> read-mac
python3 -m esptool --chip esp32s3 -p <PORT> --after no-reset read-flash 0x8000 0x1000 szpi-pt.bin
python3 -m esptool --chip esp32s3 -p <PORT> --after no-reset read-flash 0x9000 0x6000 szpi-nvs.bin
python3 -m esptool --chip esp32s3 -p <PORT> --after no-reset read-flash 0x10000 0x2000 szpi-otadata.bin

# 2. Flash the verified merged image at 0x0
python3 -m esptool --chip esp32s3 -p <PORT> write-flash --verify 0x0 v3.0.0_lckfb-szpi-esp32s3_merged.bin
```

You can also flash with desktop Chrome or Edge using the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/):

1. Under **芯片平台** (chip platform), select **乐鑫 Espressif（ESP32 系列）**, click **连接设备** (connect), and choose the verified serial port. Confirm ESP32-S3 is detected.
2. Switch to **本地 BIN** (local BIN) and open the verified `v3.0.0_lckfb-szpi-esp32s3_merged.bin` (do not choose a 2.x `lckfb-esp32s3` image).
3. Confirm the start address is `0x0`, click **开始烧录** (start flashing), and keep USB connected until complete.
4. Reboot, open a 115200 8N1 serial console, check project name `xiaotai_app`, and run `AT+HELP` and `AT+VERSION` to confirm board ID `lckfb-szpi-esp32s3` and version `3.0.0` (build 1000).

> **Confirmation log difference between `0x0` full flash and dual-slot trial OTA**: A full-chip `0x0` flash writes
> an initial `otadata` setting `ota_seq=1` directly as valid, so boot logs **do not print**
> `confirmed valid (rollback cancelled)`—this is normal. Only a dual-slot trial boot of a pending image schedules
> self-confirmation and prints `confirmed valid (rollback cancelled)`.

### Writing the inactive slot

For compatible dual-slot boards with rollback enabled. Back up first, read back the partition table to verify
`nvs` at `0x9000` and `otadata` at `0x10000`, then read `otadata`.

The 2.0.0+ layout normally uses `ota_0` at `0x20000` and `ota_1` at `0x720000`; always trust the readback from your board.
Writing only the inactive slot preserves the previous app and NVS; cross-version configuration compatibility still requires hardware verification.

```sh
python3 -m esptool --chip esp32s3 -p <PORT> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 -m esptool --chip esp32s3 -p <PORT> --after no-reset read-flash 0x10000 0x2000 board_otadata.bin
python3 tools/firmware/app_only_flash.py <OUT_DIR>/build --project <OUT_DIR>/project --port <PORT> --protect-below 0x20000 --after hard-reset --board-partition-table board_pt.bin --board-otadata board_otadata.bin
# The tool only prints the write plan. Never copy slot offsets from another board.
```

Run the printed commands in order: flash and verify the app first, then update `otadata`. Stop on any layout mismatch or failure.

- **Automatic rollback**: On a dual-slot trial boot, a bound device with auto-connect Wi-Fi confirms after reporting its device profile to the cloud; an unbound device or one without auto-connect Wi-Fi confirms 10 s after boot. Reboot, crash, or power loss before confirmation reverts to the prior slot (pending hardware test).
- **No rollback after confirmation**: Once confirmed—or after a `0x0` full-chip flash where `ota_seq=1` is set directly—the bootloader does not roll back.
- **`has not confirmed itself yet`**: The running trial slot is not yet a valid fallback. Wait for `confirmed valid (rollback cancelled)` in serial logs before reading `otadata` again.

Rollback relies on the board's rollback-enabled bootloader, which is enabled on 2.0.0+ 2.x firmware and the 3.0 `legacy-dual-ota` layout.

### First multi-file flash from a local build

Early single-slot 3.0 boards may report `board has no app slot ota_0`; do not bypass that guard.
Back up first, inspect `flasher_args.json` from the same build, then run inside `<OUT_DIR>/build`:

```sh
python3 -m esptool --chip esp32s3 -p <PORT> write-flash @flash_args
```

To preserve an existing 2.x dual-slot app, use the inactive-slot workflow above. Hold BOOT and press RST to enter download mode if the board cannot boot.

## First use

Release BOOT during normal power-up or reset so the board does not enter download mode.
A 0.2 s startup key guard ignores accidental BOOT presses right after app startup.

When the setup hotspot is ready, the device plays a local voice prompt. Scan a QR code only after connecting to Wi-Fi, for device binding or contact authorization. See [First use](../../../README.en.md#first-use).

1. **Configure Wi-Fi**: Without saved credentials, the screen shows setup guidance and starts an open `XiaoTai-XXXX` hotspot (no password). Connect on a phone (the "no internet" notice is normal), open `http://192.168.6.1` if the portal does not pop up, pick a 2.4 GHz Wi-Fi network, and submit its password. Five consecutive connection failures reopen the hotspot while preserving saved settings.
2. **Bind via QR code or manual code**: Once online, the screen displays both a QR code and a 6-digit binding code (preserving leading zeros).
   - **QR code**: Scan the on-screen QR code to open `https://xiaotai.chat/bind/qr/open?code=<6-digit-code>` and confirm binding.
   - **Manual entry**: Sign in at [XiaoTai Devices](https://xiaotai.chat/devices), choose Add device, and enter the current 6-digit code. Use the refreshed code if it expires.
3. **Home screen**: After binding, the device enters the [LVGL XiaoTai UI](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md), controlled via touch or the GPIO0 BOOT button. Boot initializes only display, backlight, and button; audio and camera open on demand.

### GPIO0 BOOT button mapping

On this board, **BOOT (GPIO0, `main` button) sits right next to RST**. Feel the button position before pressing to avoid
accidentally hitting RST and rebooting or entering download mode. See [XiaoTai interaction spec (Chinese)](../../../products/companion/INTERACTION_SPEC.md).

| State | Action | Behavior |
|---|---|---|
| Idle | Single press | Start AI conversation |
| Idle / During AI | Double press | Quick voice call to the first valid contact (WeChat before device; shows WeChat auth QR if empty when idle) |
| AI speaking | Single press | Interrupt playback and keep listening |
| Any AI state | Hold 0.7 s | Exit AI back to idle |
| Incoming ring | Single press / double press or hold 0.7 s | Answer / Reject |
| Dialing / In call | Single press | Cancel or hang up |
| Group intercom room | Hold / Release | Push-to-talk (PTT) / release to listen (no idle room-join or in-room double-press leave) |
| Idle | Release after at least 3 seconds but before 10 seconds | Reconfigure Wi-Fi only. Device binding is preserved. |
| Idle | Hold for 10 seconds | Factory reset starts immediately and clears credentials and Wi-Fi settings, even if you release at exactly 10 seconds. |

## Specifications

| Item | Configuration |
|---|---|
| Chip / framework | ESP32-S3 (QFN56, rev v0.2; module `ESP32-S3-WROOM-1-N16R8`) / **ESP-IDF v6.1.1** |
| Hardware revision | PCB V1.0.1 (observed fingerprint in [`board-identity.json`](../../../boards/lckfb/szpi-esp32s3/board-identity.json)) |
| Memory | 16 MiB QIO Flash (80 MHz) / 8 MiB Octal PSRAM (80 MHz) |
| Display / touch | 320×240 LCD (ST7789, SPI) / FT5x06 (I2C0 0x38) |
| IO expander | PCA9557 (I2C0 0x19: IO0 LCD CS, IO1 PA enable, IO2 camera power) |
| Button | GPIO0 BOOT (`main`, adjacent to RST) |
| Microphone / speaker | ES7210 (I2C0 0x41, 4-slot TDM, dual mic + electrical ref) / ES8311 (I2C0 0x18) + PA |
| Camera | DVP, GC0308 (PID `0x9b`, SCCB `0x21`) or GC2145 (PID `0x2145`) |
| Network / tier | 2.4 GHz Wi-Fi, captive portal / T2 |

## Audio and video parameters

| Item | Parameters |
|---|---|
| Capture | ES7210, 16 kHz 16-bit, I2S0 4-slot TDM (MIC1, playback reference, MIC2, unused), MIC1/MIC2 gain 24 dB |
| Playback | ES8311, 16 kHz 16-bit stereo, I2S0 standard mode (32-bit slot sharing BCLK with RX); volume 1–100 maps to −46.0–+3.5 dB (0.5 dB steps, including +3.5 dB PA compensation), 0 mutes (−95.5 dB) |
| External AEC | `esp-sr` 2.6.1 using MIC1 speech and MIC3 electrical playback reference; this board uses `CONFIG_SPIRAM_MODE_OCT=y` (Octal PSRAM), and in current 3.0 (`port/esp-idf/audio_aec_sr.c`) the internal SRAM path is enabled only for Quad PSRAM boards, so AEC is allocated in external Octal PSRAM (`mem=external`) |
| Memory headroom | 8 MiB Octal PSRAM (80 MHz) holds Wi-Fi/lwIP dynamic buffers and 2 camera framebuffers; internal RAM reserves 128 KiB (`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=131072`), Wi-Fi static RX/TX pools and RX BA window are capped at 6, and camera DMA max block stays at 8 KiB to preserve contiguous internal DMA RAM during AV calls |
| Camera & video | 320×240 YUV422, XCLK 20 MHz, 2 PSRAM framebuffers; software JPEG (`esp_new_jpeg`, 4:2:0, quality 60) produces standalone MJPEG keyframes validated by the core frame check |

## Environment and dependencies

The application toolchain is pinned to **ESP-IDF v6.1.1** (commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`,
Xtensa toolchain `esp-15.2.0_20251204`).

Source `. tools/activate_esp_idf.sh` from the repository root and check `idf.py -C firmware/esp-idf/app --version`.
Run `bash tools/setup_esp_idf.sh esp32s3` if the toolchain is missing.

Dependencies are pinned in [`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32s3/main/idf_component.yml):
`esp_codec_dev` 1.6.2, `esp32-camera` 2.1.7, `esp_new_jpeg` 1.0.2, `mqtt` 1.1.0, `esp-sr` 2.6.1
(`esp-dl` pinned to `>=3.3.12,<3.3.16`).

TiRTC SDK is fetched from the official component registry with hash verification and is not stored in git.

## Schematics and hardware sources

Hardware facts are in [`boards/lckfb/szpi-esp32s3/board.json`](../../../boards/lckfb/szpi-esp32s3/board.json),
and anonymized observed hardware identity is in [`boards/lckfb/szpi-esp32s3/board-identity.json`](../../../boards/lckfb/szpi-esp32s3/board-identity.json).

Wiring notes are in the [board README (Chinese)](../../../boards/lckfb/szpi-esp32s3/README.md).
Refer to official LCKFB documentation for schematics.

## Development

Product selection lives in [`products/companion/product.json`](../../../products/companion/product.json).
This board shares [`firmware/esp-idf/app`](../../../firmware/esp-idf/app/CMakeLists.txt), with S3 defaults in
[`firmware/esp-idf/common/chips/esp32s3`](../../../firmware/esp-idf/common/chips/esp32s3).

See the [shared app notes (Chinese)](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md) for default UI and startup flow.
Each build regenerates board tables and pins into `<OUT_DIR>/project/generated/` directly from `board.json`.

Keep these S3 memory/camera guards in `sdkconfig.defaults`: `CONFIG_SPIRAM_MODE_OCT=y` (Octal PSRAM),
`CAMERA_PSRAM_DMA` disabled (enforced at compile time), and camera DMA max block at 8 KiB (locked by host tests).

## Building

```sh
python3 tools/tirtc_sources.py fetch esp32s3-idf6.1   # fetch once
. tools/activate_esp_idf.sh
python3 tools/build.py --board lckfb-szpi-esp32s3 --out <OUT_DIR>
```

`<OUT_DIR>` must be empty or nonexistent. The staged project is placed in `project/` and build outputs in `build/`,
with the application binary at `build/xiaotai_app.bin`.

The first command fetches TiRTC into `tirtc-sdk/esp32s3-idf6.1` so builds link it automatically (`tirtc: <path>`).
Without TiRTC, builds emit a `WARNING` and omit AI chat, calls, and live view.

Pass `--tirtc-dir <dir>` for a custom path, or `--tirtc-dir ""` to disable TiRTC explicitly
(use a space and empty quotes so PowerShell does not drop an empty value).

When TiRTC is enabled, `sdkconfig.tirtc` overlays picolibc and a 1000 Hz tick rate.

## Testing

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
```

For legacy 2.x regression mapping, see [legacy tools vs 3.0 tests (Chinese)](legacy-tools.md).

## Troubleshooting

- **No boot logs after flashing**: The console runs on USB Serial/JTAG at 115200 8N1. Replug or switch cables; on macOS use `/dev/cu.*` and disable automatic DTR/RTS toggling.
- **PSRAM init failure**: Boot errors about wrong PSRAM line mode usually mean a CoreS3-Lite (Quad PSRAM) image was flashed by mistake. Use the `lckfb-szpi-esp32s3` (Octal PSRAM) image.
- **Blank display**: Check boot logs for `hal live prepare failed`. LCD CS sits on PCA9557 (`0x19`) IO0; an unresponsive expander aborts board init.
- **Touch unresponsive or misaligned**: `board.json` sets `touch_mirror_x: true` and `touch_swap_xy: true` for ST7789 landscape orientation (FT5x06, I2C0 `0x38`). Inspect I2C0 wiring, then run `AT+UI` (page/resolution), `AT+UI PERF` (refresh timing and errors), and inspect `+UI-TOUCH` (`failed_reads`, `stack_free`).
- **No audio**: Playback uses ES8311 (`0x18`), capture uses ES7210 (`0x41`), and PA enable sits on PCA9557 (`0x19`) IO1. Check `AT+STATUS` and `AT+MEM` for module readiness and memory headroom.
- **No camera frames**: The camera opens on demand, not at boot. Check sensor PID logs when opening live view or video calls (GC0308 PID `0x9b` / addr `0x21`, GC2145 PID `0x2145`); a bad PID points to PCA9557 IO2 power or XCLK.
- **No `confirmed valid (rollback cancelled)` after `0x0` full flash**: Expected behavior. Full-chip `0x0` flashing sets `ota_seq=1` valid directly; confirmation logs appear only on dual-slot trial boots of a pending image.

## Validation status and limitations

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) (build 1000) passed build and host checks. Hardware validation of the rebuilt release image is pending.

### Historical records

Hardware validation is tracked per exact image; untested or open scenarios remain explicitly pending.

#### Hardware validated (`v3.0.0-rc.5` baseline, PCB V1.0.1)

- **Offline baseline checks**: Boot, ST7789 display/backlight (including [#969](https://github.com/tangeai/xiaotai/pull/969) Mode 2 pre-CS warmup), FT5x06 touch, GPIO0 BOOT button, and serial AT diagnostics passed.
- **Online stability checks**: 24/24 AI conversations passed, 20/20 active NVS volume persistence rounds passed, and 0 B memory drift PASS.
- **Targeted fix closures**: [#969](https://github.com/tangeai/xiaotai/pull/969) (ST7789 warmup), [#1158](https://github.com/tangeai/xiaotai/pull/1158) (live view disconnect, concurrent status queries, boot stability), [#1183](https://github.com/tangeai/xiaotai/pull/1183) (QR binding `/bind/qr/open?code=` and 6-digit code), [#1221](https://github.com/tangeai/xiaotai/pull/1221) (keep room allocation when call preempts room), and [#1222](https://github.com/tangeai/xiaotai/pull/1222) (preserve shared audio output on room PTT) passed hardware validation.

#### Pending hardware validation (`v3.0.0-rc.6` & remaining items)

- `v3.0.0-rc.6` (build 6) is built and host-verified; core flows still require re-validation on that rc.6 image.
- Remaining manual and fault scenarios require hardware re-testing: 2.x-to-3.0 inactive-slot upgrade with power-loss rollback, true cold power-cycle, heavy double-talk / weak-network soak tests, and full manual UI regression.
- Cloud OTA defaults to off in the 3.0 shared build, and `boards/lckfb/szpi-esp32s3/board.json` remains `status: bring-up` until full manual sign-off is completed.
