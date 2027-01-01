# Espressif ESP-Mosaico (ESP32-S31) · 3.0 Shared Project

[3.0 AT commands and USB backup](AT.md) · [ESP32 and BK7258 serial commands](../../development/SERIAL_COMMANDS.en.md)

[Back to boards](../README.en.md)

[中文](README.md) · [English](README.en.md)

Board ID: `espressif-esp-mosaico-v3` (`xiaotai_app`), supporting core boards V1.0 and V1.2.
At boot the firmware probes I2C0 to detect the hardware revision before powering rails. See
[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) for the stable release.

## Flashing

| File | Bytes | SHA-256 |
|---|---:|---|
| [v3.0.0_espressif-esp-mosaico-v3.irisfw](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_espressif-esp-mosaico-v3.irisfw) | 3,756,729 | `f632e5f6bbacb51d2f8a853deb9365199e5ff2899c56585ea001df7046ec6eb0` |
| [v3.0.0_espressif-esp-mosaico-v3_app.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_espressif-esp-mosaico-v3_app.bin) | 5,990,608 | `0f223a78c7cd37c2e76a27f4cf21ab0daa9f6c69092eac6ba88010da8605f834` |

Before installation, compare the file digest with [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt). Stop on any mismatch.

### Critical safety rule: factory partition protection (`0x0`–`0x20FFFF`)

> **Warning: NEVER run full-chip erase (`erase-flash` / `erase_flash`) or write at `0x0`!**
> `0x0`–`0x20FFFF` is the protected factory area holding the bootloader (`0x2000`), partition table (`0x8000`),
> `otadata` (`0x9000`), `phy_init` (`0xb000`), `sysmeta` (`0xc000`, Vibe Mode network settings),
> `vibe_mode` recovery (`0x20000`), `coredump` (`0x1e0000`), and shared `nvs` (`0x200000`).
> Overwriting this range destroys the factory recovery system.

XiaoTai must be flashed **ONLY to `main_app` (`ota_0` @ `0x210000`)**. Read back the board's partition table first and
confirm `main_app` starts at `0x210000`, fits the image, and does not overlap a following `assets` partition.

Measured boards can have a `0x770000` `main_app` slot (followed by `assets` @ `0x980000`) instead of the project table's `0xdf0000`.

### Installing the stable release (choose the app BIN or IrisFW)

Download the matching file from [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) and
verify its SHA-256 against `v3.0.0_SHA256SUMS.txt` (`Get-FileHash -Algorithm SHA256` on Windows,
`sha256sum` on Linux, `shasum -a 256` on macOS). Stop on any layout, version, or checksum mismatch:

- **Application only (recommended)**: `v3.0.0_espressif-esp-mosaico-v3_app.bin` (5,990,608 B, SHA-256 `0f223a78c7cd37c2e76a27f4cf21ab0daa9f6c69092eac6ba88010da8605f834`). Enter ROM download mode and write ONLY at `0x210000`, preserving `0x0`–`0x20FFFF` and shared NVS.
- **Partition-table update via Vibe Mode**: `v3.0.0_espressif-esp-mosaico-v3.irisfw` (3,756,729 B, SHA-256 `f632e5f6bbacb51d2f8a853deb9365199e5ff2899c56585ea001df7046ec6eb0`). Only for compatible Vibe Mode recovery (>= 0.2.0); it also updates the `0x8000` partition table sector. Never flash it as a raw BIN with esptool.

The commands below target **esptool 5.x** (on **esptool 4.x**, replace `read-mac`, `read-flash`, and `write-flash` with `read_mac`, `read_flash`, and `write_flash`).
Save backups outside the repository; see [USB backup](AT.md#usb). On macOS, select `/dev/cu.*` and disable automatic DTR/RTS toggling.

```sh
# 1. Hold BOOT while powering on to enter ROM download mode; read back partition table and back up shared NVS
python3 -m esptool --chip esp32s31 -p <PORT> --before no-reset --after no-reset --no-stub read-flash 0x8000 0xc00 board_pt.bin
python3 -m esptool --chip esp32s31 -p <PORT> --before no-reset --after no-reset --no-stub read-flash 0x200000 0x10000 mosaico-nvs.bin

# 2. After verifying slot capacity and SHA-256, flash ONLY main_app (0x210000)
python3 -m esptool --chip esp32s31 -p <PORT> --before no-reset --after watchdog-reset --no-stub write-flash --verify 0x210000 v3.0.0_espressif-esp-mosaico-v3_app.bin
```

After reboot, open a 115200 8N1 console on the TinyUSB CDC port (`XiaoTai Mosaico`) and run `AT+HELP` and `AT+VERSION`
to verify board ID `espressif-esp-mosaico-v3` and version `3.0.0` (build 1000).

Because there is only one app slot, there is no automatic rollback; re-enter download mode and restore a backup app if boot fails.

### App-only flashing from a local build

Read back the board partition table first, then run `app_only_flash.py` to print the write plan.
Execute the printed command only after confirming that `xiaotai_app.bin` writes solely to `0x210000` and `0x2000`/`0x8000`/`0x9000` are skipped.

```sh
python3 -m esptool --chip esp32s31 -p <PORT> --before no-reset --after no-reset --no-stub read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py output/mosaico/build --project output/mosaico/project \
    --port <PORT> --before no-reset --after watchdog-reset --board-partition-table board_pt.bin
```

Never run a full-project flash or `write-flash @flash_args`, which would overwrite the factory bootloader, partition table, and `otadata`.

ROM download mode note (observed 2026-12-16): enter download mode first and replace `--before default-reset` with `--before no-reset`.
Sending `default-reset` on the ROM port reboots back into the factory system, re-enumerating USB and breaking esptool before any write occurs.

Two ways to enter download mode: hold BOOT during power-on, or send the UART-bridge download sequence over the running USB CDC port
(raise RTS with DTR low, then drop RTS while DTR is high). The ROM port reappears with the same USB serial number, though the OS port name may change.

## First use

1. **Network (native Wi-Fi & read-only fallback)**: The S31 [default build config](../../../firmware/esp-idf/common/chips/esp32s31/sdkconfig.defaults) disables hotspot portal and serial provisioning. The firmware uses saved NVS credentials first; when absent and import is allowed, it reads Wi-Fi credentials read-only from Vibe Mode's `sysmeta` partition (`shared` namespace: `wifi_ssid`, `wifi_password`). If offline, verify a working 2.4 GHz network in Vibe Mode first.
2. **Bind via QR code or manual code**: Once online, the 480x480 screen displays a QR code and a 6-digit binding code (preserving leading zeros).
   - **QR code**: Scan the QR code to open `https://xiaotai.chat/bind/qr/open?code=<6-digit-code>` and confirm.
   - **Manual entry**: Sign in at [XiaoTai Devices](https://xiaotai.chat/devices), choose Add device, and enter the 6-digit code; use the refreshed code if it expires.
3. **XiaoTai UI**: After binding, the device enters the 480x480 square [LVGL XiaoTai UI](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md) (`lcd480-square` theme, sharing animated faces, status bar, and pages with the 480x320 landscape theme). Swipe left on home for the clock and right to return; `--:--` is shown until NTP sync completes.

On the serial console, start with `AT+HELP`, then follow [AT commands](AT.md) to run AT+UI (resolution and theme) and AT+UI PERF (refresh timing and errors).

### Function button (GPIO7) mapping

The **Function button (GPIO7, active-low, internal pull-up, 30 ms debounce)** is mapped as the `main` user key.
POWER and BOOT are not exposed to the app (BOOT enters ROM download mode at power-on).
See [XiaoTai interaction spec (Chinese)](../../../products/companion/INTERACTION_SPEC.md).

| State | Action | Behavior |
|---|---|---|
| Idle | Single press | Start AI conversation |
| Idle / During AI | Double press | Quick voice call to the first valid contact (WeChat before device; shows WeChat auth QR if empty when idle) |
| AI speaking | Single press | Interrupt playback and keep listening |
| Any AI state | Hold 0.7 s | Exit AI back to idle |
| Incoming ring | Single press / double press or hold 0.7 s | Answer / Reject |
| Dialing / In call | Single press | Cancel or hang up |
| Group intercom room | Hold / Release | Push-to-talk (PTT) / release to listen (no idle room-join or in-room double-press leave) |
| Idle | Release after at least 3 seconds but before 10 seconds | Reconfigure Wi-Fi only. Device binding is preserved. The AP portal is off by default. Check saved networks or configure Wi-Fi in Vibe Mode. |
| Idle | Hold for 10 seconds | Factory reset starts immediately and clears credentials and Wi-Fi settings, even if you release at exactly 10 seconds. |

## Specifications

| Item | Configuration |
|---|---|
| Chip / framework | ESP32-S31 (320 MHz, dual-core RISC-V, 512 KiB shared HP SRAM/DMA) / **ESP-IDF v6.1.1** |
| Hardware revision | Core board V1.0 / V1.2 (auto-detected at boot; anonymized identity in [`board-identity.json`](../../../boards/espressif/esp-mosaico-v3/board-identity.json)) |
| Memory | 16 MiB QIO Flash / 16 MiB Octal PSRAM (200 MHz, `SPIRAM_XIP_FROM_PSRAM` enabled) |
| Display | 480x480 AMOLED (CO5300, QSPI SPI2 @ 40 MHz, CS GPIO50, D0–D3 GPIO36/51/35/9; SCLK/RST: 44/42 on V1.0, 42/44 on V1.2) |
| Touch | CST9217 (core board V1.0) or CST9220 (core board V1.2), I2C `0x5a` @ 400 kHz |
| Audio | ES8311 (I2C `0x19` @ 400 kHz, I2S0 16 kHz duplex: MCLK 54 / BCLK 37 / WS 49 / DIN 40 / DOUT 52; PA GPIO45, 120 ms enable delay) |
| Buttons / power | Function (GPIO7, `main`), POWER/BOOT not for app; VCC_3V3 soft-start GPIO60 (active-low 50 ms PWM), V1.0 codec rail GPIO56 |
| Console / USB | USB 2.0 OTG (TinyUSB CDC `XiaoTai Mosaico`, PID `0x4001`); early boot logs on UART0 (GPIO58/59) |
| Network / tier | ESP32-S31 **native Wi-Fi** (no ESP-Hosted coprocessor), read-only `sysmeta` fallback / T2 (no camera) |

## Audio and video parameters

| Item | Parameters |
|---|---|
| Capture | ES8311, 16 kHz 16-bit I2S0 duplex (MCLKx256), 2-channel capture: left microphone (`ADCL`, 30 dB gain) + right playback reference (`DACR`) for AEC |
| Playback | ES8311, 16 kHz 16-bit stereo + PA (GPIO45, 120 ms enable delay); per `audio_es8311.c` / `es8311.c`, volume 1–100 maps to **−46.0 to +3.5 dB** (0.5 dB steps, including +3.5 dB PA compensation), 0 mutes (**−95.5 dB**) |
| Echo cancellation (AEC) | `esp-sr` 2.6.1 at 16 kHz (512 samples / 32 ms); per `port/esp-idf/audio_aec_sr.c`, uses `AEC_MODE_FD_HIGH_PERF`, `AEC_NLP_LEVEL_AGGR`, filter length 4, and matched 100 Hz 2nd-order Butterworth HPF (`hpf=1`) on mic and ref; allocated in external Octal PSRAM (`mem=external`) |
| Memory & thread join (PR #1274) | `3.0` (`f5137a34`+) enables `-Os`, `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=64`, 128 KiB internal reserve (`131072`), `SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY`, `NVS_ALLOCATE_CACHE_IN_SPIRAM`, `MBEDTLS_EXTERNAL_MEM_ALLOC` / `DYNAMIC_BUFFER`, Wi-Fi static RX/TX/BA pools `6/6/6` with 4 `ESP_WIFI_*IRAM_OPT` options off, and TiRTC 2.6.3 `thread_join.c` reclamation (`rtc_join`) for `esp32s31-idf6.1` |
| Camera | No onboard camera (external expansion modules are not supported) |

## Environment and dependencies

Uses **ESP-IDF v6.1.1** and the matching RISC-V toolchain (`riscv32-esp15.2.0_20251204`).
The shared project keeps the L1 data cache round-robin arbiter (`port/esp-idf/cache_arbiter.c`) and the BBPLL clock
recovery constructor (`port/esp-idf/boot_s31.c`) before peripheral access.

Dependencies are pinned in [`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32s31/main/idf_component.yml)
and [`dependencies.lock`](../../../firmware/esp-idf/common/chips/esp32s31/dependencies.lock):

`esp_tinyusb` 2.3.0 (`tinyusb` 0.21.0~6), `esp_lcd_co5300` 2.2.0, `esp_codec_dev` 1.6.2, `mqtt` 1.1.0, `esp-sr` 2.6.1,
and `esp-dl` `>=3.3.12,<3.3.16` (locked at 3.3.15).

TiRTC uses the official `esp32s31-idf6.1` package (v2.6.3, `libTiRTC.a` SHA-256 `223ca3a660af2aedb02f882358afb9ecfa866ddd61756ad622c19b5bc2259cb8`).
When enabled, `sdkconfig.tirtc` overlays picolibc and a 1000 Hz tick rate, and `thread_join.c` links `--wrap=SA_platInit` / `--wrap=SA_ThreadCloseHandle`.

## Schematics and hardware sources

Hardware facts live in [`boards/espressif/esp-mosaico-v3/board.json`](../../../boards/espressif/esp-mosaico-v3/board.json),
and anonymized identity records live in [`boards/espressif/esp-mosaico-v3/board-identity.json`](../../../boards/espressif/esp-mosaico-v3/board-identity.json).

Wiring and power sequencing notes are in the [board README (Chinese)](../../../boards/espressif/esp-mosaico-v3/README.md)
and [`board_hooks.c`](../../../boards/espressif/esp-mosaico-v3/board_hooks.c). Refer to official Espressif ESP-Mosaico documentation for schematics.

## Development

Product selection lives in [`products/companion/product.json`](../../../products/companion/product.json).

The board uses the [shared ESP-IDF app](../../../firmware/esp-idf/app) with chip defaults and partition table in
[esp32s31 chip profile](../../../firmware/esp-idf/common/chips/esp32s31). The board table and power hooks are generated automatically at build time.

Core boards V1.0 and V1.2 share one binary: before enabling power, I2C0 (GPIO0/1) probes the IMU (`0x69`) and fuel gauge (`0x55`).

Any ACK selects V1.0 (reusing I2C0, driving GPIO56 codec rail high, QSPI SCLK/RST GPIO44/42); explicit NACK on both selects V1.2
(opening I2C1 on SDA 56 / SCL 3, QSPI SCLK/RST GPIO42/44).

Keep the PSRAM/DMA split guards in `sdkconfig.defaults` (`SPIRAM_MALLOC_ALWAYSINTERNAL=64`, `SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`,
Wi-Fi `6/6/6`, `MBEDTLS_HARDWARE_GCM=n`); they are locked by `tools/tests/test_s31_profile.py`.

## Building

```sh
. tools/activate_esp_idf.sh
python3 tools/tirtc_sources.py fetch esp32s31-idf6.1
python3 tools/build.py --board espressif-esp-mosaico-v3 --product companion --out output/mosaico \
    --tirtc-dir tirtc-sdk/esp32s31-idf6.1
```

The output directory must be empty or nonexistent. The application binary is written to `output/mosaico/build/xiaotai_app.bin`
and the staged project to `output/mosaico/project`. The build auto-detects `tirtc-sdk/esp32s31-idf6.1` at the repo root.

To verify local features without TiRTC, skip fetching and pass `--tirtc-dir ""`
(use a space and empty quotes so Windows PowerShell does not drop an empty value); real-time calls, AI chat, and room intercom are disabled without TiRTC.

## Testing

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/build.py --validate
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
python3 -m unittest tools/tests/test_s31_profile.py tools/tests/test_app_only_flash.py
```

## Troubleshooting

- **Board does not boot into XiaoTai after flashing**: Confirm you wrote ONLY `main_app` (`0x210000`) with `--after watchdog-reset`; never run `write-flash @flash_args` or write to `0x0`.
- **No USB device on host**: The shared app exposes TinyUSB CDC-ACM (PID `0x4001`); early boot logs also output on UART0 (GPIO58/59). Hold BOOT while powering on to re-enter ROM download mode.
- **esptool disconnects mid-command on ROM port**: Confirm `--before no-reset --no-stub` is passed so `default-reset` does not reboot into the factory system.
- **`set-target esp32s31` reports unknown target**: Activate ESP-IDF v6.1.1; older IDF releases do not support `esp32s31`.
- **Display or touch issues**: Verify revision probing (V1.0 uses I2C0, V1.2 uses I2C1, touch address `0x5a`), then follow [AT commands](AT.md) to run AT+UI and AT+UI PERF and inspect `+UI-TOUCH` (`failed_reads`, `stack_free`).
- **Cannot connect to Wi-Fi**: Portal and serial provisioning are off by default. Run `AT+NET` and `AT+NET DIAG`; if no Wi-Fi is saved in NVS, verify a working 2.4 GHz network in Vibe Mode (`sysmeta`).
- **No audio**: Audio uses ES8311 (`0x19`) and PA GPIO45; check `AT+STATUS` and `AT+MEM` for init status and heap headroom.

## Validation status and limitations

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) (build 1000) passed build and host checks. Hardware validation of the rebuilt release image is pending.

### Historical records

Validation status is tracked per exact release and build baseline; untested items remain pending hardware verification.

#### Compiled and host-verified baselines

- **`v3.0.0-rc.6` (build 6)**: Built with ESP-IDF v6.1.1 + official TiRTC 2.6.3; host packaging verified `_app.bin` (6,246,192 B), `.irisfw` (3,798,324 B), and the app-only write plan.
- **`3.0` branch post-PR #1274 (`f5137a34`)**: With PSRAM/DMA split defaults and TiRTC 2.6.3 `thread_join.c` enabled, strict `--release` build `xiaotai_app.bin` shrank to 5,937,328 B (−308,864 B) and static DIRAM dropped to 208,482 B (−51,946 B); ELF checks confirmed `--wrap` routing with zero `ts_service.o` duplicate joins, and host tests passed.

#### Recorded hardware observations (2026-12-16, core board V1.2)

- ROM download mode identified ESP32-S31 (revision v0.0, USB-OTG), requiring `--before no-reset --no-stub` to connect and `--after watchdog-reset` to boot the app.
- Partition table readback at `0x8000` confirmed factory `main_app` (`ota_0`) at `0x210000` with size `0x770000` before `assets` (spiffs @ `0x980000`, `0x680000`); `app_only_flash.py --board-partition-table` blocks oversized or overlapping writes.
- esptool reported NRV32 / 32 MB PSRAM on that V1.2 sample versus the 16 MB PSRAM config; runtime PSRAM size, Flash JEDEC ID, and USB VID/PID require dedicated probe verification.

#### Pending hardware validation and limitations

- Full hardware validation on current `3.0` (including PR #1274) is pending: boot and AI-call DMA headroom, multi-round fast re-entry largest-block recovery, 480x480 CO5300 display and CST9217/CST9220 touch, ES8311 playback and AEC double-talk, native Wi-Fi with `sysmeta` fallback, and Function button gestures.
- Single-app-slot layout has no automatic OTA rollback. Validation packages must specify both `--board` and `--build-dir` with receipt verification and must never be written to `0x0`.
- `boards/espressif/esp-mosaico-v3/board.json` remains `status: bring-up`; expansion modules (such as cameras) are not supported.
