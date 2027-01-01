# Waveshare ESP32-P4 3.5-inch (rev3) · 3.0 Shared Project

[3.0 AT commands and USB backup](AT.md) · [ESP32 and BK7258 serial commands](../../development/SERIAL_COMMANDS.en.md)

[Back to boards](../README.en.md)

[中文](README.md) · [English](README.en.md)

Board ID: `waveshare-esp32-p4-wifi6-touch-lcd-3-5` (`xiaotai_app`), for ESP32-P4 rev3.1–3.99, 16 MB Flash, 32 MB PSRAM, and a 480×320 display.

Onboard ESP32-C6 provides Wi-Fi over ESP-Hosted 3.0.7. See [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) for the stable release. Never cross-flash Waveshare P4 4.3C images or its C6 factory updater.

## Flashing

| File | Bytes | SHA-256 |
|---|---:|---|
| [v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin) | 6,816,528 | `ca707c13364599042b789e5dd42b514a7e539e00508cb18294d2f15e7acb323d` |

Before installation, compare the file digest with [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt). Stop on any mismatch.

### Confirm the board and prevent cross-flashing

> **Warning: prevent cross-flashing.** Connect to the onboard **UART / USB TO UART** (CH343) Type-C port, not USB OTG.
> Close all serial monitors and verify **ESP32-P4 rev3.1–3.99, 16 MB Flash** with `esptool flash-id` and `read-mac`.

Never flash **Waveshare P4 4.3C (`waveshare-esp32p4-touch-lcd-43c-v10`, rev1.0–1.99, 32 MB Flash, `factory-dual-ota` and `c6-factory-updater`)** images onto this board.
On macOS, select the matching `/dev/cu.*` device and disable automatic DTR/RTS toggling in your serial monitor.

### Full-chip installation (esptool & Web Flasher)

Download `v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin` from the
[v3.0.0 release page](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) and verify its SHA-256 against `v3.0.0_SHA256SUMS.txt`.

Use `Get-FileHash -Algorithm SHA256` on Windows, `sha256sum` on Linux, or `shasum -a 256` on macOS. Stop on any mismatch.

**Flashing a merged image at `0x0` overwrites NVS (Wi-Fi credentials and device binding).** This board uses a single-slot layout (no `otadata`, no `ota_0`/`ota_1`, and no automatic OTA rollback).

Back up the partition table (`0x8000`, 4 KiB), `nvs` (`0x9000`, 16 KiB), and `phy_init` (`0xF000`, 4 KiB) to a private folder outside the repository first. See [USB backup](AT.md#usb).

The commands below target **esptool 5.x** (on **esptool 4.x**, replace `flash-id`, `read-mac`, `read-flash`, and `write-flash` with `flash_id`, `read_mac`, `read_flash`, and `write_flash`):

```sh
# 1. Verify chip revision/MAC and back up partition table, NVS, and phy_init (default single-slot esp32p4 layout only)
python3 -m esptool --chip esp32p4 -p <PORT> flash-id
python3 -m esptool --chip esp32p4 -p <PORT> read-mac
python3 -m esptool --chip esp32p4 -p <PORT> --after no-reset read-flash 0x8000 0x1000 p4-35-pt.bin
python3 -m esptool --chip esp32p4 -p <PORT> --after no-reset read-flash 0x9000 0x4000 p4-35-nvs.bin
python3 -m esptool --chip esp32p4 -p <PORT> --after no-reset read-flash 0xf000 0x1000 p4-35-phy.bin

# 2. Flash the verified merged image at 0x0 (never at the 0x10000 app slot offset)
python3 -m esptool --chip esp32p4 -p <PORT> write-flash --verify 0x0 v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin
```

You can also flash with desktop Chrome or Edge using the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/):

1. Under **芯片平台** (chip platform), select **乐鑫 Espressif（ESP32 系列）**, click **连接设备** (connect), and select the CH343 serial port. Confirm ESP32-P4 is detected.
2. Switch to **本地 BIN** (local BIN) and open the verified `v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin`.
3. Confirm the start address is `0x0`, click **开始烧录** (start flashing), and keep USB connected until complete.
4. Reboot, open a 115200 8N1 serial console, check project name `xiaotai_app`, and run `AT+HELP` and `AT+VERSION` to confirm board ID `waveshare-esp32-p4-wifi6-touch-lcd-3-5` and version `3.0.0` (build 1000).

The P4 image does not update the onboard C6 firmware. If a brand-new board never broadcasts a provisioning hotspot, see [Coprocessor firmware](#coprocessor-firmware).

### App-only flashing after a local build

Back up first and read back the partition table from the same port. Verify `nvs` at `0x9000` (`0x4000`, 16 KiB), `phy_init` at `0xF000` (`0x1000`, 4 KiB), and the single `factory` app slot at `0x10000` (`0xFF0000`).
The tool only prints the write command; stop on any layout mismatch.

```sh
python3 -m esptool --chip esp32p4 -p <PORT> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <OUT_DIR>/build --project <OUT_DIR>/project \
    --port <PORT> --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
# Prints: python -m esptool --chip esp32p4 -p <PORT> --before default-reset --after hard-reset write-flash 0x10000 <OUT_DIR>/build/xiaotai_app.bin
```

Run only when writing a local application to `0x10000` (on esptool 4.x use `read_flash` / `write_flash`). Do not full-chip erase or flash the full project.

### Full flash vs. NVS-preserving development flash

A full merged image overwrites the bootloader, partition table, and NVS. To preserve existing binding, follow the app-only steps above.
App-only flashing preserves storage, though boot may still update network history (`wifi_cfg` from 2.x is read-only; new entries go to `xiaotai_net`).

Because this board has only one `factory` app slot and no automatic rollback, recover a non-booting build by re-flashing over the CH343 serial port.

## First use

When no Wi-Fi credentials are stored, the default [LVGL XiaoTai UI (Chinese)](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md) shows provisioning guidance.
Use either web hotspot provisioning or serial provisioning. If 2.x Wi-Fi credentials already exist in `nvs`, the board reuses them automatically.

**Web provisioning**

When the setup hotspot is ready, the device plays a local voice prompt. Scan a QR code only after connecting to Wi-Fi, for device binding or contact authorization. See [First use](../../../README.en.md#first-use).

1. Connect your phone to the open hotspot `XiaoTai-XXXX` (no password; "No Internet" is normal).
2. Open `http://192.168.6.1`, select a 2.4 GHz Wi-Fi network, and submit the password.
3. After verifying and saving the credentials, the board reboots and connects.

**Serial provisioning**

Open the CH343 serial console at 115200 8N1, wait for `interactive console started (active=1)`, and send:

```text
wifi-set "<Wi-Fi SSID>" "<Password>"
```

Use `""` for open networks. The device replies `+NET-WIFI: accepted=1` and then reports progress:

| Log | Meaning |
|---|---|
| `+NET-WIFI: provision=verifying` | Attempting to connect |
| `+NET-WIFI: provision=rejected` | Connection failed; check SSID/password and resend |
| `+NET-WIFI: provision=done` | Credentials saved; device is rebooting |

Run `AT+NET` at any time (`connected=1` confirms connectivity). You can also use `wifi-set` to switch Wi-Fi on an already connected board.

**QR or manual binding**

Once online, an unbound device displays both a QR code and a 6-digit numeric code (preserving leading zeros).

- **QR binding**: Scan the QR code on your phone to open `https://xiaotai.chat/bind/qr/open?code=<6-digit-code>` and confirm.
- **Manual binding**: Sign in to the [XiaoTai devices page](https://xiaotai.chat/devices), choose "Add Device", and enter the 6-digit code; use the refreshed code if it expires.

After binding succeeds, the device enters the home screen. AI chat, calls, and live view require a build linked with TiRTC.

### GPIO35 main button interaction mapping

This board declares a single physical `main` button (GPIO35, active-low, internal pull-up, 50 ms debounce) complementary to touch input.
See the [XiaoTai interaction spec (Chinese)](../../../products/companion/INTERACTION_SPEC.md) for the complete specification.

| State | Action | Behavior |
|---|---|---|
| Idle | Single press | Start AI conversation |
| Idle / During AI | Double press | Quick voice call to first valid contact (WeChat first, then device; empty list does not dial and shows WeChat auth QR when idle) |
| AI speaking | Single press | Interrupt playback and continue listening |
| Any AI sub-state | Hold 0.7 s | Exit AI conversation back to idle |
| Incoming ringing | Single press / Double or hold 0.7 s | Single press answers; double press or 0.7 s hold rejects |
| Dialing / In call | Single press | Cancel call or hang up |
| Multi-user room | Hold / Release | Hold to talk (PTT), release to listen (idle does not join room; in-room double press does not leave) |
| Idle | Release after at least 3 seconds but before 10 seconds | Reconfigure Wi-Fi only. Device binding is preserved. |
| Idle | Hold for 10 seconds | Factory reset starts immediately and clears credentials and Wi-Fi settings, even if you release at exactly 10 seconds. |

## Specifications

| Item | Details |
|---|---|
| SoC / SDK | ESP32-P4 (rev3.1–3.99, rev3.2 observed, 400 MHz) / **ESP-IDF v6.1.1** |
| Revision & identity | rev3 (hardware profile in [`board-identity.json`](../../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board-identity.json)) |
| Memory | 16 MiB QIO Flash / 32 MiB Hex PSRAM (200 MHz) |
| Partition layout | Default single-slot [`partitions.csv`](../../../firmware/esp-idf/common/chips/esp32p4/partitions.csv): `nvs` `0x9000` (16 KiB), `phy_init` `0xF000` (4 KiB), `factory` `0x10000` (`0xFF0000`) |
| Display / Theme | 480×320 landscape color LCD (ST7796, SPI2 @ 80 MHz, PWM backlight GPIO28) / LVGL `lcd480` theme |
| Touch | FT5x06 (shared I2C1 `0x38`, reset GPIO29; observed chip `0x64` / vendor `0x11`) |
| Audio | ES8311 (I2C1 `0x18` @ 100 kHz, I2S1 16 kHz duplex, PA enable GPIO53 active-high) |
| Camera | OV5647 (MIPI CSI 2-lane RAW10, 1280×960 @ 45 fps, SCCB `0x36`), P4 hardware H.264 encoder |
| Button | Single physical `main` button (GPIO35, active-low, internal pull-up, 50 ms debounce) |
| Network / Serial | Onboard ESP32-C6 coprocessor (SDIO 4-bit 40 MHz, ESP-Hosted 3.0.7) / CH343 UART0 (115200 8N1) |
| Tier | T3 (color display + audio + H.264 camera) |

## Audio and video parameters

| Item | Parameters |
|---|---|
| Capture | ES8311, 16 kHz 16-bit, I2S1 (MCLK 13, BCLK 12, WS 10, DIN 11, DOUT 9, 256× MCLK, DMA 6×240 frames), shared I2C1 (`0x18`, 100 kHz); 2-ch duplex: ch0 mic (30 dB default gain, 6 dB steps 0–30 dB), ch1 playback reference for AEC |
| Playback | ES8311 DAC, speaker PA enable on GPIO53 (active-high, 120 ms settle, default off); volume 1–100 maps to **−46.0 to +3.5 dB** (0.5 dB steps with +3.5 dB PA compensation), 0 = mute (**−95.5 dB**), per `hal/drivers/esp-idf/audio_es8311.c` and `hal/drivers/es8311/es8311.c` |
| Acoustic Echo Cancellation (AEC) | `esp-sr` 2.6.1 (`port/esp-idf/audio_aec_sr.c`): on ESP32-P4 uses **`AEC_MODE_FD_HIGH_PERF`**, `AEC_NLP_LEVEL_AGGR`, `filter_length=4` (16 kHz / 512-sample 32 ms blocks) with a matched 2nd-order Butterworth 100 Hz HPF on mic and ref; allocated in **external 32 MiB Hex PSRAM (`mem=external`)** (the internal SRAM path is enabled only for ESP32-S3 Quad PSRAM boards) |
| Network audio | 3.0 default is G.711 A-law (`alaw` / `g711a`), 8 kHz mono |
| Memory strategy | 32 MiB Hex PSRAM (200 MHz) holds general `malloc >= 64 B`, Wi-Fi/lwIP buffers, NVS cache, mbedTLS, AEC, and camera buffers; 256 KiB L2 cache, 128 KiB reserved internal DMA pool (`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=131072`), SDIO TX/RX queues capped at 10 each |
| Camera & encoding | OV5647 over MIPI CSI (2-lane RAW10, 1280×960 binning @ 45 fps), shared I2C1/SCCB (`0x36`, 100 kHz, ID `0x300A`/`0x300B` = `0x5647`); P4 ISP outputs YUV420 (1,843,200 B/frame, 3 PSRAM buffers), `rotation=3` (270° clockwise), 3 anti-flicker register writes (`0x3A00`/`0x3C00`/`0x3C01`), hardware H.264 (`esp_h264` 1.4.1) |

## Environment and dependencies

The board manifest declares ESP-IDF 6.1, and the current verified toolchain is **ESP-IDF v6.1.1** (commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`, `riscv32-esp-elf-gcc 15.2.0` / `esp-15.2.0_20251204`).
See [chip build and validation packages (Chinese)](../../../firmware/esp-idf/common/chips/README.md#单板构建与验证包).

The ESP-IDF port must link `port/esp-idf/cache_arbiter.c`: ESP-IDF 6.1 sets P4's shared L1 data cache arbiter to a mode that can livelock; switching it back to round-robin prevents boot-time access faults.

Wi-Fi runs on the onboard ESP32-C6 coprocessor via ESP-Hosted 3.0.7 over SDIO (4-bit, 40 MHz; CLK 18, CMD 19, D0–D3 14–17, active-low reset GPIO54) and `esp_wifi_remote` 1.6.5.

Two build-time overlay patches apply to a build-directory copy of ESP-Hosted (coprocessor app-desc readback and P4 SDIO streaming RX bounce buffer) without modifying the upstream cache. The C6 must run `eh_cp_wifi_sta` with ESP-Hosted protocol 3.0.7 (`provisioning: manual`).

Pinned components in [`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32p4/main/idf_component.yml) and [`dependencies.lock`](../../../firmware/esp-idf/common/chips/esp32p4/dependencies.lock):

- Display, audio, and video: `esp_lcd_st7796` 1.5.0, `esp_codec_dev` 1.6.2, `esp_video` 2.6.0 (`esp_cam_sensor` 2.7.0, `esp_ipa` 2.5.0, `esp_sccb_intf` 1.0.0), and `esp_h264` 1.4.1.
- Network, voice, and UI: `esp_hosted` 3.0.7, `esp_wifi_remote` 1.6.5, `mqtt` 1.1.0, `esp-sr` 2.6.1 (`esp-dl` `>=3.3.12,<3.3.16`, locked at 3.3.15), and LVGL 9.5.0.

Official 3.0 TiRTC prebuilt binaries are indexed in [`net/rtc/sources.json`](../../../net/rtc/sources.json) (`esp32p4-idf6.1`, 2.6.3, `lib/libTiRTC.a` SHA-256 `b2340c660f902667acebda28b0f9216f7ae4482ca7f1d8019b14e8b6bbd2fff5`) and fetched on demand with SHA-256 verification.

## Schematics and hardware references

- Hardware facts: [`boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json`](../../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json)
- Observed hardware identity: [`boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board-identity.json`](../../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board-identity.json)
- Wiring notes: [board manifest README (Chinese)](../../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/README.md). Refer to Waveshare's official documentation for schematics.

## Development

Product selection lives in [`products/companion/product.json`](../../../products/companion/product.json).
The board shares [`firmware/esp-idf/app`](../../../firmware/esp-idf/app/CMakeLists.txt), with ESP32-P4 defaults in [`firmware/esp-idf/common/chips/esp32p4`](../../../firmware/esp-idf/common/chips/README.md).

The entry point is the shared `xiaotai_esp_app_start()` (see [shared app notes (Chinese)](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)), with no board-specific hooks.
Logs and serial commands run on UART0 (CH343, 115200 8N1); run `AT+HELP` after `interactive console started (active=1)`.

The active UI lives in `app/companion_ui` (480×320 landscape matches the `lcd480` theme), sessions in `core/live`, and cloud/binding assembly in `core/cloud`.
Each build regenerates board tables, Hosted defaults, and P4 defaults into `<OUT_DIR>/project/generated/` directly from `board.json`.

## Building

```sh
python3 tools/tirtc_sources.py fetch esp32p4-idf6.1   # fetch once
. tools/activate_esp_idf.sh
python3 tools/build.py --board waveshare-esp32-p4-wifi6-touch-lcd-3-5 --out <OUT_DIR>
```

`<OUT_DIR>` must be empty or nonexistent. The staged project is placed in `project/` and build outputs in `build/`, with the application binary at `build/xiaotai_app.bin`.

The first command fetches TiRTC into `tirtc-sdk/esp32p4-idf6.1` so builds automatically overlay `sdkconfig.tirtc` (`CONFIG_LIBC_NEWLIB=y` and `CONFIG_FREERTOS_HZ=1000`).
Without TiRTC, builds emit a `WARNING` and omit AI chat, calls, and live view.

Pass `--tirtc-dir <dir>` for a custom path, or `--tirtc-dir ""` to disable TiRTC explicitly (use a space and empty quotes so PowerShell does not drop an empty value).

## Testing

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
```

## Troubleshooting

- **`hal live prepare failed: <err>` at boot**: Board table initialization failed; network, UI, and AT console will not start.
- **No Wi-Fi or provisioning hotspot on a brand-new board**: Check [Coprocessor firmware](#coprocessor-firmware). If the serial console is reachable, run `AT+COMPANION` / `AT+COMPANION LIVE` to verify `project=eh_cp_wifi_sta` and `protocol=3.0.7`, and inspect `AT+NET DIAG`.
- **New firmware fails to boot**: This board has only one `factory` app slot (no `otadata` / `ota_0`) and no automatic rollback. Re-flash the app or full image over the CH343 serial port.
- **Touch unresponsive or misaligned**: `board.json` sets `touch_mirror_y: true` and `touch_swap_xy: true` (FT5x06, I2C1 `0x38`, reset GPIO29). Inspect I2C1 wiring, then use [AT.md](AT.md) UI diagnostics (`AT+UI` for page and 480×320 resolution, `AT+UI PERF` for refresh timing and `+UI-TOUCH` `failed_reads` / `stack_free`).
- **`Store access fault` or `Load access fault` on a valid address at boot**: Verify `cache_arbiter.c` is linked (`l1_dcache_round_robin` present in the symbol table).
- **Bootloader size overflow during build**: Keep `CONFIG_BOOTLOADER_LOG_LEVEL_WARN=y` in `sdkconfig.defaults`.

### Coprocessor firmware

If a brand-new board stays on the boot screen and never broadcasts a provisioning hotspot, check the serial log.

ESP-Hosted may report a protocol mismatch (for example C6 `0.0.0` vs. P4 `3.0.7`) or `fault=2` (unsupported preparation state, not a wrong Wi-Fi password). Boards already connecting normally do not need the transitional update.

> [!CAUTION]
> **Never flash Waveshare P4 4.3C's `c6-factory-updater` or merged image onto this board.**
> 4.3C targets P4 rev1.0–1.99 with 32 MB Flash and dual OTA slots (`ota_0`). This board targets P4 rev3.1–3.99 with 16 MB Flash and a single `factory` slot (no `ota_0`).

#### Transitional upgrade for brand-new boards: factory protocol to ESP-Hosted 3.0.7

**For brand-new boards or boards whose user data may be erased.** Both full-chip flashes overwrite the P4 bootloader, partition table, and `nvs`, erasing Wi-Fi, binding, and settings.
Stop if data must be preserved or a prior upgrade outcome is uncertain.

Download both official release images and verify every SHA-256 before flashing:

- Transitional image: [v0.5.5_waveshare-esp32p4-3.5_merged.bin](https://github.com/tangeai/xiaotai-esp32/releases/download/v0.5.5/v0.5.5_waveshare-esp32p4-3.5_merged.bin) ([checksums](https://github.com/tangeai/xiaotai-esp32/releases/download/v0.5.5/SHA256SUMS.txt))
  - SHA-256: `3a8cf0e6ccc7e80b0fbb0b2dc5749ae3b7827d7ee2a4c8de31d41e1365415378`
- Return image: [v3.0.0 merged image for this board](#full-chip-installation-esptool--web-flasher), SHA-256 `ca707c13364599042b789e5dd42b514a7e539e00508cb18294d2f15e7acb323d` (verify against `v3.0.0_SHA256SUMS.txt`).

1. **Flash the transitional image.** Connect to the UART / USB TO UART port (not USB OTG), close serial monitors, and verify ESP32-P4 rev3.1–3.99 and 16 MB Flash with `esptool flash-id` (`flash_id` on 4.x). Write `v0.5.5` at `0x0` (not `0x10000`). Do not download or flash C6 firmware separately.
2. **Wait for automatic C6 update and verify version.** Keep powered and monitor UART0 at 115200. Do not press buttons, cut power, or re-flash during the SDIO update. After reboot, confirm `firmware 3.0.7-xiaotai.5 verified after activation; no update`, or send `AT+COMPANION` and verify `project=eh_cp_wifi_sta`, `version=3.0.7-xiaotai.5`, `protocol=3.0.7`, and `OK`.

   **Stop here if the version cannot be confirmed.** On `no update path`, `write result uncertain`, `an earlier update is unconfirmed`, or boot loops, save the redacted boot log for maintainers instead of re-flashing repeatedly.

3. **Flash back to 3.0 after C6 confirmation.** Close monitors and write `v3.0.0` at `0x0` on the same port. Verify the running P4 version and ESP-Hosted `3.0.7` on both sides, provision Wi-Fi per [First use](#first-use), confirm `AT+NET` reports `connected=1`, and power-cycle to re-check.

**Pending hardware validation.** Save redacted logs if the update outcome is uncertain or the UI stays on the boot screen.

## Validation status and limitations

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) (build 1000) passed build and host checks. Hardware validation of the rebuilt release image is pending.

### Historical records

- `v3.0.0-rc.6` (build 6) is built and host-verified; **hardware validation is pending**. Fast answer/hangup still carries a reset risk (see [#804](https://github.com/tangeai/xiaotai/issues/804)). Two targeted checks on `49eda131` apply only to that earlier commit.
- Cloud OTA defaults to off in the 3.0 shared build, and the single-slot `factory` layout has no dual-slot rollback. `boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json` remains `status: bring-up` until full hardware sign-off completes.
- Early rev3.2 tests used app-only writes and sample signaling. They did not verify cloud login or full-image installation. Check the C6 version and record `AT+NET` after setup. Stop flashing if the upgrade result is uncertain.

### Hardware validated (historical `44036bb1` rev3.2 baseline)

Tested on `44036bb1` (last commit before [#455](https://github.com/tangeai/xiaotai/pull/455), rev3.2) with TiRTC 2.6.3 against a test endpoint, app-only flash:

- **Boot**: First frame in 2.0 s, 480×320, 0 display errors, 0 serial errors.
- **Network & binding**: Existing Wi-Fi and binding preserved; first boot online in 10.4 s (Wi-Fi 7.3 s); 5/5 soft resets back online in 9.1–12.5 s.
- **Internal RAM**: 227,591 B free after 2 min online, 112,640 B largest block, 152,932 B boot low-water mark.
- **Coprocessor**: ESP32-C6 protocol 3.0.7.

### Pending hardware validation

- Display colors/orientation, finger touch, and GPIO35 `main` button.
- AI voice chat, speaker noise floor, ES8311 volume curve and external PSRAM AEC double-talk, camera orientation/video, device calls, and WeChat calls.
- Web provisioning (C6 AP), serial provisioning, QR binding, true cold power-cycle, and full `v3.0.0-rc.6` regression.
- Default production endpoint login, freshly built bootloader/partition table, brand-new board C6 transitional upgrade, soak testing, and post-`44036bb1` changes (including `esp_video` 2.6.0).
