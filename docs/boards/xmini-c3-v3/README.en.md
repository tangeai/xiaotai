# Xmini-C3 V3 · 3.0 Basic Edition (T1)

[3.0 AT commands and USB backup](AT.md) · [ESP32 and BK7258 serial commands](../../development/SERIAL_COMMANDS.en.md)

[Back to boards](../README.en.md) · [中文](README.md) · [English](README.en.md)

Board ID: `xmini-c3-v3`. Applies to **V3 wiring only**, with a 128×64 monochrome OLED (SSD1306), ES8311 audio codec, and one GPIO9 BOOT button. No touch panel, camera, software AEC, or external RAM (PSRAM).

## Flashing

| File | Bytes | SHA-256 |
|---|---:|---|
| [v3.0.0_xmini-c3-v3_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_xmini-c3-v3_merged.bin) | 2,168,592 | `cda76c9332c93f1c75dc179c23851259a45b1558b02df3100f508f4ff71a520c` |

Before installation, compare the file digest with [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt). Stop on any mismatch.

### Confirm the board and back up first

- Supports **V3 wiring only** (I2C0 SDA GPIO0 / SCL GPIO1, PA enable GPIO10). Earlier wiring revisions (I2C on GPIO3/4, PA on flash supply pin GPIO11) are unsupported; never cross-flash them.
- ESP32-C3 native USB Serial/JTAG is not a unique board ID. When multiple boards are attached, unplug/replug to identify the port and verify the chip MAC with `esptool`.
- This board uses the single-slot [`partitions.csv`](../../../firmware/esp-idf/common/chips/esp32c3/partitions.csv) layout (`nvs` at `0x9000` size `0x4000`, `phy_init` at `0xf000` size `0x1000`, `factory` at `0x10000` size `0xff0000`; **no `otadata` or secondary OTA slot**). Before any full-chip write, follow [USB backup and flashing commands](AT.md#usb) to back up the partition table, `nvs`, and `phy_init` outside the repository.

### Full-chip installation

Download `v3.0.0_xmini-c3-v3_merged.bin` from the [v3.0.0 release page](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) and verify its SHA-256 against `v3.0.0_SHA256SUMS.txt` on that page. Stop if the board ID or digest differs.

SHA-256 commands: Windows `Get-FileHash -Algorithm SHA256 "BIN-path"`, Linux `sha256sum "BIN-path"`, macOS `shasum -a 256 "BIN-path"`.

**The merged image overwrites Wi-Fi and binding credentials in NVS, and this single-slot layout has no automatic OTA rollback.** Back up first, close serial monitors, and connect the USB Serial/JTAG port with a data cable.

On macOS, select `/dev/cu.*` and disable automatic DTR/RTS toggling in your serial tool.

**Option 1: esptool CLI (recommended)**

The command below uses **esptool 5.x** hyphenated subcommands (on **esptool 4.x**, replace `write-flash` with `write_flash`; check `python3 -m esptool --help`):

```sh
python3 -m esptool --chip esp32c3 -p PORT write-flash --verify 0x0 v3.0.0_xmini-c3-v3_merged.bin
```

**Option 2: Web Flasher (local BIN)**

1. Open the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/) in desktop Chrome or Edge. Under chip platform, select Espressif (ESP32 series), click connect, choose the board's serial port, and verify ESP32-C3 detection.
2. Select local BIN mode, load the verified `v3.0.0_xmini-c3-v3_merged.bin`, confirm the flash offset is `0x0` (not the `0x10000` app slot), and start flashing.
3. After verification and reboot, open a 115200 8N1 serial console, check `xiaotai_app`, and run `AT+HELP` and `AT+VERSION` to confirm board ID `xmini-c3-v3` and version `3.0.0` (build 1000).

The rc.6 checks **skipped voice tests** on this board (see [Memory and Flash ledger](#memory-and-flash-ledger) and [Validation status and known limitations](#validation-status-and-known-limitations)). Verify display, provisioning, button input, and binding first.

### App-only development upgrade (preserving NVS)

To preserve existing storage, back up first and verify the cloud environment per the [legacy storage notes (Chinese)](../../../boards/xmini/c3-v3/README.md). Read back the installed partition table on the same USB port, then inspect the generated app-only write plan (on esptool 4.x, use `read_flash`):

```sh
python3 -m esptool --chip esp32c3 -p PORT --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <out-dir>/build --project <out-dir>/project --port PORT --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
```

The second command validates the layout and prints the write plan without flashing. Proceed only if it writes `xiaotai_app.bin` at `0x10000`; stop on any layout mismatch.

Do not run full-project flash or `write-flash @flash_args` for app-only updates because they overwrite the bootloader and partition table. App-only writes do not make NVS read-only at runtime; connecting to a saved network can still update Wi-Fi history.

## First use

Keep the GPIO9 BOOT button released during normal power-on or reset so the chip does not enter download mode.

When the setup hotspot is ready, the device plays a local voice prompt. Scan a QR code only after connecting to Wi-Fi, for device binding or contact authorization. See [First use](../../../README.en.md#first-use).

1. **Wi-Fi setup**: If Wi-Fi credentials already exist, the board attempts to connect first. Otherwise, join the open `XiaoTai-` hotspot (the "no internet" warning is normal) and open `http://192.168.6.1` to select a 2.4 GHz network and submit its password. Alternatively, send `AT+NET WIFI <ssid-hex> <password-hex|->` over the local USB console (use `-` for open networks). Hex encoding is not encryption; never paste real commands into logs or issues.
2. **QR or manual binding**: Once online and unbound, the 128×64 monochrome display renders a compact ASCII status view with a binding QR code and six-digit numeric code (keeping leading zeros):
   - **QR binding**: Scan the on-screen QR code to open `<service-base>/bind/qr/open?code=<6-digit-code>` (default `https://xiaotai.chat/bind/qr/open?code=<6-digit-code>`) and complete authorization.
   - **Manual binding**: Sign in on the [XiaoTai device page](https://xiaotai.chat/devices), open Add device, and enter the six-digit code; if it expires, wait for the refreshed code.
3. **Verify online status**: After binding completes, the display switches to `BOUND`. Confirm status with `AT+STATUS`, `AT+NET`, and `AT+BIND`.

### GPIO9 BOOT single-button mapping

This board has one software-readable physical button (GPIO9 BOOT as `main`, active-low, internal pull-up, 80 ms debounce). See the full [companion interaction specification (Chinese)](../../../products/companion/INTERACTION_SPEC.md). On the 3.0 `status_panel` (`app/status_panel/src/live_screen.c`):

| State | Action | Behavior |
|---|---|---|
| Idle | Single click | Start AI conversation (subject to current 3.0 voice RAM limit below) |
| Idle / AI active | Double click | Quick audio call to the first valid contact (WeChat before device; no call if empty) |
| AI speaking | Single click | Interrupt speech and keep listening |
| AI connecting / any AI sub-state | Single/double click while connecting; hold 0.7 s in any sub-state | Exit AI conversation back to idle |
| Incoming call ringing | Single click / double click or hold 0.7 s | Single click answers; double click or 0.7 s hold rejects |
| Dialing / in call | Single click | Cancel dialing or hang up |
| Active intercom room | Hold / release | Hold to talk (PTT), release to listen (no idle room-join or double-click leave binding) |
| Binding confirm pending / failed or cancelled | Single click | Confirm binding when pending; retry when failed or cancelled |
| Idle | Release after at least 3 seconds but before 10 seconds | Reconfigure Wi-Fi only. Device binding is preserved. |
| Idle | Hold for 10 seconds | Factory reset starts immediately and clears credentials and Wi-Fi settings, even if you release at exactly 10 seconds. |

## Specifications

| Item | Configuration |
|---|---|
| Chip / framework | ESP32-C3, 16 MB Flash, 384 KiB main D/IRAM (400 KiB total SRAM incl. 16 KiB cache), **no PSRAM** / **ESP-IDF v6.1.1** (compatible with `6.1.0`) |
| Display | 128×64 1-bit monochrome OLED (SSD1306, I2C0 `0x3C` or alternate `0x3D`, SDA GPIO0 / SCL GPIO1, 400 kHz) |
| Audio | ES8311 (I2C0 `0x18` or alternate `0x19`), I2S0 (MCLK GPIO8, BCLK GPIO7, WS GPIO5, DIN GPIO6, DOUT GPIO4), PA enable GPIO10 (active-high) |
| Button | GPIO9 BOOT (`main`, active-low, internal pull-up, 80 ms debounce) |
| Network | Integrated 2.4 GHz Wi-Fi, captive-portal web provisioning and serial provisioning |
| Absent | Camera, touch, PSRAM, software AEC, secondary OTA slot |
| Tier / interaction | T1 / `display-key` + `compact` ASCII status panel (CJK font disabled, saving ~230 KB Flash) |

### Interaction downgrade

The shared [`companion`](../../../products/companion/product.json) product assembles at tier T1 for this board. Config generation selects the `status` renderer (`xiaotai_status_panel`, excluding LVGL, `xiaotai_ui_core`, and CJK glyphs), `display-key` interaction, and `compact` layout:

- Small monochrome panels do not use the full LVGL UI and do not include unmerged post-3.0 monochrome layouts; absence of touch falls back to button control (P5).
- T1 excludes plugins (P6).
- Absence of a camera omits camera components and video encoding (P4).

## Audio and video parameters

The 3.0 default network audio codec is mono G.711 A-law (PCMA, `alaw`) at 8 kHz.

| Item | Parameter |
|---|---|
| Capture | ES8311, 16 kHz 16-bit, I2S0 2-slot (microphone + chip loopback reference), 256× MCLK, 4 DMA descriptors × 240 frames, 24 dB mic gain |
| Playback | ES8311, 16 kHz 16-bit 2-slot; PA GPIO10 active-high with 120 ms enable delay; volume `1–100` maps to `-46.0..+3.5 dB` (0.5 dB steps with +3.5 dB PA level compensation), `0` = mute (`-95.5 dB`) |
| Echo cancellation (AEC) | **No software AEC**: [`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32c3/main/idf_component.yml) does not depend on `esp-sr`, so `port/CMakeLists.txt` does not build `xiaotai_aec_backend` |
| Video | None: T1 omits `xiaotai_hal_camera`, video codecs, and color framebuffers |

## Environment and dependencies

Current 3.0 release builds use **ESP-IDF v6.1.1** (`dependencies.lock` and `net/rtc/sources.json` support `6.1.0` and `6.1.1`, RISC-V toolchain `riscv32-esp15.2.0_20251204`).

Managed components are pinned in [`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32c3/main/idf_component.yml) (`esp_codec_dev` 1.6.2, `mqtt` 1.1.0).

The SSD1306 driver is a pure-C driver in `hal/drivers`. Optional TiRTC uses official archive 2.6.3 (`esp32c3-idf6.1` in [`net/rtc/sources.json`](../../../net/rtc/sources.json), requiring `picolibc` and a 1000 Hz tick), fetched and hash-verified outside git.

## Hardware references

See [`board.json`](../../../boards/xmini/c3-v3/board.json) for hardware facts and [`board-identity.json`](../../../boards/xmini/c3-v3/board-identity.json) for anonymized identity observations.

Wiring and 0.5.5 storage migration details are documented in the [board package README (Chinese)](../../../boards/xmini/c3-v3/README.md).

## Development

Product selection lives in [`product.json`](../../../products/companion/product.json) and the entry point is the [shared ESP-IDF app](../../../firmware/esp-idf/app/main/main.c). Board wiring is generated from `board.json` with no custom board hooks.

The [chip defaults](../../../firmware/esp-idf/common/chips/esp32c3/sdkconfig.defaults) enable on-demand MQTT payloads (`CONFIG_XIAOTAI_PORT_MQTT_PAYLOAD_ON_DEMAND=y`), compact subscribers (`CONFIG_XIAOTAI_FRAMEWORK_COMPACT_SUBSCRIBERS=y`), captive-portal provisioning, and serial provisioning.

## Building

Run one of the following from the repository root with an empty or non-existent output directory. To explicitly disable TiRTC auto-detection, pass `--tirtc-dir ""` (space plus empty quotes so both Bash and Windows PowerShell preserve the empty value):

```sh
python3 tools/build.py --board xmini-c3-v3 --out <out-dir> --tirtc-dir ""
```

To build with TiRTC, fetch the official archive first (automatically layers `sdkconfig.tirtc` for `picolibc` and 1000 Hz tick):

```sh
python3 tools/tirtc_sources.py fetch esp32c3-idf6.1
python3 tools/build.py --board xmini-c3-v3 --out <out-dir> --tirtc-dir tirtc-sdk/esp32c3-idf6.1
```

The staged project is under `<out-dir>/project` and the application binary is `<out-dir>/build/xiaotai_app.bin`. Linking TiRTC does not guarantee a working voice session on v3.0.0; see [Memory and Flash ledger](#memory-and-flash-ledger).

## Testing

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
```

### Memory and Flash ledger

Historical baseline (2026-12-18, ESP-IDF 6.1.0 clean tree, default build without TiRTC, size-optimized):

| Item | Bytes | Notes |
|---|---:|---|
| Static DRAM (`.data` + `.bss`) | 55,940 (13,436 + 42,504) | All components combined |
| IRAM code (shared SRAM with DRAM on C3) | 50,750 | |
| DRAM total | 106,690 / 321,296 (33.21%) | 214,606 bytes left for heap, task stacks, and Wi-Fi runtime |
| Flash `.text` | 925,504 | |
| Flash `.rodata` etc. | 247,598 | |
| Total image | 1,237,074 (`.bin` `0x12e1c0`) | 7% of `0xff0000` app slot |
| 3.0 layers (`xiaotai_*`, board pkg, `main`) | DRAM 22,732 / Flash code 153,548 / Flash data 5,283 | Largest: net engine (Flash 36,422), port layer, shared L6 app (DRAM 4,341) |

Provisioning toggle comparison (2026-12-26, ESP-IDF 6.1.1, without TiRTC): enabling portal and serial provisioning produced a 1,585,920-byte image with DRAM rising from 154,236 to 154,426 bytes (166,870 bytes left at link time, excluding runtime portal/Wi-Fi heap).

### Historical records

The `v3.0.0-rc.6` merged package with TiRTC is 2,120,096 bytes.

Current 3.0 memory reductions and voice bottleneck (#422):

- Contacts default to 16 devices and 16 WeChat contacts (`XIAOTAI_DESK_CONTACTS_MAX`, range 16–64 each).
- The monochrome OLED uses only a 1 KB driver page buffer plus a 2 KB runtime 8-row RGB565 strip, with no full color framebuffer and no CJK font on non-touch T1.
- `core/media/src/pipeline.h` reduces the no-PSRAM AI burst playback queue to 400 ms (`BURST_BYTES_INTERNAL = 3,200` `uint16_t` slots, i.e., `6,400 B` / `6.25 KiB`).
- **Hard bottleneck**: The official `esp32c3-idf6.1` TiRTC 2.6.3 Mini archive pinned in `net/rtc/sources.json` allocates three fixed `32,768 B` `rtc_thread` stacks (`98,304 B` for the three stacks alone, plus `tg_taskq` and runtime heap). On ESP32-C3 without PSRAM (384 KiB main D/IRAM), creating the third 32 KiB thread stack runs out of contiguous internal RAM even with application-layer reductions, so AI voice and calls cannot establish normally on rc.6.

## Troubleshooting

- **No boot log after flashing**: Console output uses native USB Serial/JTAG. Replug or switch USB data cable and open 115200 8N1; on macOS, use `/dev/cu.*` and disable automatic DTR/RTS toggling.
- **`hal live prepare failed: <code>` in logs**: Board initialization failed, so network, UI, and AT commands do not start. Check I2C0 (SDA GPIO0, SCL GPIO1) wiring and power; failure on either ES8311 (`0x18`/`0x19`) or SSD1306 (`0x3C`/`0x3D`) stops bring-up.
- **Logs appear, but commands do not respond**: Wait for `interactive console started (active=1)` before sending `AT+HELP`. If `interactive console init failed` appears, display and network still run without serial AT. This board does not register AT+UI, AT+UI PERF, AT+COMPANION, or desktop-only AT+HAL.
- **Not connected to Wi-Fi**: Run `AT+NET` (`connected=1` connected, `state=unconfigured` no saved Wi-Fi, `provisioning=1` provisioning active).
- **Flipped display**: `board.json` defaults to `mirror_x: true` and `mirror_y: true`; verify orientation if using a different OLED module batch.
- **Out of memory or immediate return to idle on AI start**: Run `AT+MEM` and inspect `kind=internal` free heap and `min_free`. On rc.6, AI voice hits the TiRTC 2.6.3 fixed 32 KiB thread-stack OOM described above.

## Validation status and known limitations

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) (build 1000) passed build and host checks. Hardware validation of the rebuilt release image is pending.

### Historical records

- **`v3.0.0-rc.6` (build 6)**: Compiled and host-package verified (ESP-IDF v6.1.1, TiRTC 2.6.3). Full-chip installation, display, physical button, and fresh provisioning/binding are **pending hardware validation**; voice tests are **skipped**. `boards/xmini/c3-v3/board.json` remains `status: bring-up`.
- **Historical hardware observation (`3.1` branch PR #1156 app-only `factory` baseline, not `3.0` / `v3.0.0-rc.6`)**: That `3.1` bring-up observed OLED first-frame log, existing Wi-Fi/binding reconnect, login, contact sync, and MQTT heartbeat; physical button and fresh provisioning were not tested; `AT+AI START` still failed with OOM on TiRTC 2.6.3 fixed 32 KiB `rtc_thread` stacks and returned to idle. PR #1156's C3 I2C/GPIO static-table reduction landed only on `3.1` (not in `3.0` / `v3.0.0-rc.6`), and this record does not replace full-image hardware validation of `v3.0.0-rc.6`.
- **Board identity status**: `boards/xmini/c3-v3/board-identity.json` records only anonymized hardware facts verified from manifests, chip config, and merged bring-up history; silicon revision and flash JEDEC ID remain pending live `esptool` probe backfill.
- Contacts default to 16 devices and 16 WeChat contacts in platform order; omitted contacts cannot be dialed out, while omitted devices can still ring in showing their device ID.
- Supports V3 wiring only; earlier wiring with PA on flash supply pin GPIO11 is unsupported.
- Single-slot `factory` layout with cloud OTA disabled by default in 3.0 shared builds; dual-slot automatic OTA rollback is not available.
