# Waveshare ESP32-C6-Touch-AMOLED-1.8 V2 · 3.0 Shared Build (T1)

[3.0 AT Reference & USB Backup](AT.md) · [ESP32 & BK7258 Serial Commands](../../development/SERIAL_COMMANDS.en.md)

[Back to Supported Boards](../README.en.md)

[中文](README.md) · [English](README.en.md)

`waveshare-esp32-c6-touch-amoled-1-8-v2` (`xiaotai_app`) runs on a standalone ESP32-C6 MCU (16 MB Flash, 512 KB internal SRAM, no PSRAM). Do not flash the ESP32-P4 onboard C6 coprocessor firmware. The stable release is [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0).

Check your hardware revision first. This guide applies only to **hardware V2** (CO5300 display, CST820 touch).

V1 uses different display and touch controllers, and V3 (PCB silkscreen V1.2) changes several pins; neither can use this firmware. See the [vendor hardware revision notes](https://docs.waveshare.net/ESP32-C6-Touch-AMOLED-1.8/).

## Flashing

| File | Bytes | SHA-256 |
|---|---:|---|
| [v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin) | 6,110,208 | `99d79bda0ec7765410f5dd94b3edf59a65d3a34add54f0dc9bd8fbe5f1034bf5` |

Before installation, compare the file digest with [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt). Stop on any mismatch.

### Board Identification and Anti-Cross-Flash Warning

> **Warning: Never cross-flash.** This board uses ESP32-C6 native USB Serial/JTAG (not a unique board ID). Close all serial monitors, confirm the hardware is **V2 (CO5300 + CST820)**, and verify **ESP32-C6, 16 MB Flash**, and chip MAC with `esptool flash-id` and `read-mac`.

Never flash V1, V3 (PCB silkscreen V1.2), ESP32-P4 onboard C6 coprocessor firmware, or ESP32-C3/S3 images onto this board. If the port will not connect, hold BOOT (GPIO9) while plugging in USB to enter download mode. On macOS, select `/dev/cu.*` and disable automatic DTR/RTS toggling.

### Full-Chip Install (CLI and Web Flasher)

Download `v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin` (6,110,208 bytes) from [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0).

Verify its SHA-256 digest (`99d79bda0ec7765410f5dd94b3edf59a65d3a34add54f0dc9bd8fbe5f1034bf5`) against `v3.0.0_SHA256SUMS.txt` (`Get-FileHash -Algorithm SHA256` on Windows, `sha256sum` on Linux, `shasum -a 256` on macOS). Stop if the board ID or digest does not match.

**Flashing a merged image at `0x0` overwrites Wi-Fi and binding credentials in NVS.** This board uses a single-slot layout (no `otadata`, no `ota_0`/`ota_1`, no automatic rollback).

Back up the partition table (`0x8000`, 4 KiB), `nvs` (`0x9000`, 24 KiB), and `phy_init` (`0xf000`, 4 KiB) to a private directory outside the repository first; see [USB backup](AT.md#usb).

The commands below target **esptool 5.x** (on **esptool 4.x**, replace `flash-id`, `read-mac`, `read-flash`, and `write-flash` with `flash_id`, `read_mac`, `read_flash`, and `write_flash`):

```sh
# 1. Verify chip/MAC and back up partition table, NVS, and phy_init (default single-slot esp32c6 layout only)
python3 -m esptool --chip esp32c6 -p <PORT> flash-id
python3 -m esptool --chip esp32c6 -p <PORT> read-mac
python3 -m esptool --chip esp32c6 -p <PORT> --after no-reset read-flash 0x8000 0x1000 c6-18-pt.bin
python3 -m esptool --chip esp32c6 -p <PORT> --after no-reset read-flash 0x9000 0x6000 c6-18-nvs.bin
python3 -m esptool --chip esp32c6 -p <PORT> --after no-reset read-flash 0xf000 0x1000 c6-18-phy.bin

# 2. Flash the verified merged image at 0x0 (never at app slot 0x10000)
python3 -m esptool --chip esp32c6 -p <PORT> write-flash --verify 0x0 v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin
```

You can also flash with desktop Chrome or Edge via the [XiaoTai Web Flasher](https://xiaotai.chat/web-flasher/):

1. Under **Chip Platform**, choose **Espressif (ESP32 Series)**, click **Connect Device**, select the board's USB Serial/JTAG port, and confirm ESP32-C6 is detected.
2. Switch to **Local BIN** and open the verified `v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin`.
3. Confirm the start offset is `0x0`, click **Start Flashing**, and keep USB connected until completion.
4. After reboot, open a 115200 8N1 serial console, confirm project `xiaotai_app`, and send `AT+HELP` and `AT+VERSION` to verify board ID `waveshare-esp32-c6-touch-amoled-1-8-v2` and version `3.0.0` (build 1000).

Voice tests were **skipped** on `v3.0.0-rc.6` for this board. Start with display, touch, provisioning, and binding checks.

### App-Only and Split Flashing for Local Builds

To preserve `nvs`, back up first, read back the installed partition table, and verify `nvs` at `0x9000` (`0x6000`, 24 KiB), `phy_init` at `0xf000` (`0x1000`, 4 KiB), and the single `factory` app slot at `0x10000` (`0xff0000`). The helper prints the command only and aborts on any mismatch:

```sh
python3 -m esptool --chip esp32c6 -p <PORT> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <OUT_DIR>/build --project <OUT_DIR>/project \
    --port <PORT> --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
# Prints: python -m esptool --chip esp32c6 -p <PORT> --before default-reset --after hard-reset write-flash 0x10000 <OUT_DIR>/build/xiaotai_app.bin
```

After generating a project under [Building](#building), you can also inspect `flasher_args.json` to confirm `nvs` is untouched and run split flashing (bootloader, partition table, and app without erasing `nvs`):

```sh
idf.py -C <OUT_DIR>/project -B <OUT_DIR>/build -p <PORT> flash monitor
```

[`partitions.csv`](../../../firmware/esp-idf/common/chips/esp32c6/partitions.csv) has only one `factory` app slot (`0x10000`) and no OTA rollback slot. If a local image fails to boot, re-flash over USB. Partition offsets match 2.x, but direct reuse of legacy settings is still pending hardware validation.

## First Use

On boot, the display shows the portrait LVGL XiaoTai UI (368x448). BOOT (GPIO9) doubles as the main key; do not hold BOOT during power-on or the chip enters download mode. If no Wi-Fi is saved, the provisioning screen appears; use either portal or serial provisioning.

**Web Portal Provisioning**

When the setup hotspot is ready, the device plays a local voice prompt. Scan a QR code only after connecting to Wi-Fi, for device binding or contact authorization. See [First use](../../../README.en.md#first-use).

1. Connect your phone to the `XiaoTai-XXXX` open hotspot shown on screen ("No Internet" is expected).
2. Open `http://192.168.6.1` in the phone browser, choose a 2.4 GHz Wi-Fi network, and submit its password.
3. The device verifies and saves the credentials, then reboots online.

**Serial Provisioning**

Open the 115200 8N1 USB Serial/JTAG console. Once ready, send one line (use `""` for open networks):

```text
wifi-set "<SSID>" "<PASSWORD>"
```

The device replies `+NET-WIFI: accepted=1`, followed by `+NET-WIFI: provision=verifying`, `rejected`, or `done` (saved and rebooting). Send `AT+NET` after reboot to confirm `connected=1`.

**QR or Manual Binding**

Once online, an unbound device shows both a QR code and a 6-digit binding code (keeping leading zeros):

- **QR binding**: Scan the on-screen QR code to open `https://xiaotai.chat/bind/qr/open?code=<6-digit-code>` and confirm.
- **Manual binding**: Sign in to the [XiaoTai devices page](https://xiaotai.chat/devices), choose Add Device, and enter the 6-digit code; use the refreshed code if it expires.

If no hotspot appears, release BOOT, reboot, and inspect [network status](../../development/SERIAL_COMMANDS.en.md). On-device validation of these steps is pending.

### GPIO9 BOOT Main Key Mapping

The board exposes one physical main key `main` (GPIO9 / BOOT, active-low, internal pull-up, 80 ms debounce) alongside touch input. See [INTERACTION_SPEC.md](../../../products/companion/INTERACTION_SPEC.md) for the full product specification.

| State | Action | Behavior |
|---|---|---|
| Idle | Single click | Start AI chat (voice tests skipped on rc.6) |
| Idle / AI chat | Double click | Quick audio call to first valid contact (WeChat before device; shows WeChat auth QR when empty on Idle) |
| AI speaking | Single click | Interrupt playback and keep listening |
| Any AI sub-state | Long press 0.7 s | Exit AI chat to Idle |
| Incoming ringing | Single click / double click or 0.7 s hold | Click to answer; double click or 0.7 s hold to reject |
| Dialing / in call | Single click | Cancel dialing or hang up |
| In intercom room | Hold / release | Hold to talk (PTT), release to listen (idle does not join; double click does not leave) |
| Idle | Release after at least 3 seconds but before 10 seconds | Reconfigure Wi-Fi only. Device binding is preserved. |
| Idle | Hold for 10 seconds | Factory reset starts immediately and clears credentials and Wi-Fi settings, even if you release at exactly 10 seconds. |

## Specifications

| Item | Details |
|---|---|
| SoC / Framework | ESP32-C6 (160 MHz) / **ESP-IDF v6.1.1** |
| Hardware Revision & Identity | Hardware V2 (see [`board-identity.json`](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board-identity.json)) |
| Memory | 16 MB Flash (XM25QH128D per schematic), 512 KB internal SRAM, no PSRAM |
| Partition Layout | Default single-slot [`partitions.csv`](../../../firmware/esp-idf/common/chips/esp32c6/partitions.csv): `nvs` `0x9000` (24 KiB), `phy_init` `0xf000` (4 KiB), `factory` `0x10000` (`0xff0000`) |
| Display / Theme | 1.8" AMOLED, CO5300 (QSPI host 1 @ 40 MHz, SCLK 0, D0–D3 1–4, CS 5, `gap_x=16`, 4-row strip `transfer_pixels=1472`, switch-only), 368x448 portrait; LVGL 9.5.0 XiaoTai UI (`lcd320` portrait adaptation preferred with touch) |
| Touch | CST820 (shared I2C0 `0x15` @ 400 kHz, SDA 8 / SCL 7, polling; INT 15 unused) |
| IO Expander | TCA9554PWR (shared I2C0 `0x20`): P4 panel reset, P5 touch reset (both active-low), P7 NS4150B PA enable (active-high); P3 AXP2101 `SYS_OUT` unread |
| Audio | ES8311 (shared I2C0 `0x18` @ 400 kHz, I2S0 16 kHz 2-slot), single mic, single speaker, NS4150B PA via TCA9554 P7 |
| Buttons | BOOT (GPIO9, active-low, internal pull-up, 80 ms debounce, `main`); PWR managed by AXP2101 (`software_readable=false`) |
| Network / Console | On-chip Wi-Fi (portal & serial provisioning) / native USB Serial/JTAG (115200 8N1) |
| Absent | PSRAM, camera, software AEC |
| Tier | T1 |

The panel has no independent backlight dimming (power on/off only). The onboard IMU, RTC, microSD slot, and battery gauge are not yet wired in firmware.

## Audio and Video Parameters

| Item | Parameters |
|---|---|
| Capture | ES8311, 16 kHz 16-bit, I2S0 (MCLK 19, BCLK 20, WS 22, DIN 21, DOUT 23, MCLK 256x, DMA 4x160 frames) 2-slot bus format; single onboard mic (default gain 24 dB, 6 dB steps 0–30 dB) |
| Playback | ES8311 DAC with NS4150B PA enabled active-high via TCA9554 (`0x20`) P7; volume 1–100 maps to **-46.0 to +3.5 dB** (0.5 dB steps with +3.5 dB PA level compensation), 0 = mute (**-95.5 dB**) per `hal/drivers/esp-idf/audio_es8311.c` and `hal/drivers/es8311/es8311.c` |
| AEC | None (`esp-sr` is not included in `esp32c6` `idf_component.yml`; `BUS_CODEC_AEC` disabled) |
| Network Audio | 3.0 default G.711 A-law (`alaw` / `g711a`), 8 kHz mono |
| Video | None (no camera) |

## Environment and Dependencies

The pinned toolchain is **ESP-IDF v6.1.1** (commit `051e4c4eb20346e043cdd47bc388fde75ff8af63`, RISC-V toolchain `riscv32-esp-elf-gcc 15.2.0` / `esp-15.2.0_20251204`); see [single-board build and validation packages](../../../firmware/esp-idf/common/chips/README.md#单板构建与验证包).

Component versions are pinned in [`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32c6/main/idf_component.yml) and [`dependencies.lock`](../../../firmware/esp-idf/common/chips/esp32c6/dependencies.lock): `esp_lcd_co5300` 2.2.0, `esp_codec_dev` 1.6.2, `mqtt` 1.1.0, plus LVGL 9.5.0 via the shared project.

TiRTC uses the official ESP-IDF 6.1 prebuilt component 2.6.3 (`esp32c6-idf6.1` in [`net/rtc/sources.json`](../../../net/rtc/sources.json), `lib/libTiRTC.a` SHA-256 `a659d6064e546e92fd57232d9a23f870cd4f82b1930d8465df20fff6d2fe3d3f`).

The contract requires `newlib`, `CONFIG_FREERTOS_HZ=1000`, `StaticTask_t=336` bytes, and `StaticSemaphore_t=84` bytes. Files are fetched and hash-verified outside Git.

## Schematics and Hardware Data

- [Vendor Schematic](https://files.waveshare.com/wiki/ESP32-C6-Touch-AMOLED-1.8/ESP32-C6-Touch-AMOLED-1.8-Schematic.pdf), SHA-256 `6bc07ff8bd40298e20f60a6f4f99550f5215f85457504c78bbfb16a348f6b56d`
- [Hardware IR](hardware-ir.json): records whether each fact comes from the schematic, 2.x reference code, or both
- Hardware identity metadata: [`board-identity.json`](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board-identity.json)
- [Board manifest](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json) and [board notes (Chinese)](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/README.md)

## Development

Edit the board manifest for wiring changes, [`board_hooks.c`](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board_hooks.c) for TCA9554 reset/PA sequencing, and the [ESP32-C6 chip profile](../../../firmware/esp-idf/common/chips/esp32c6/) for memory, partition, and component defaults.

Product choices live in [`products/companion/product.json`](../../../products/companion/product.json), using the [shared LVGL XiaoTai UI entry](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md).

For 368x448 with touch, `app/companion_ui/src/companion_start.c` prefers the `lcd320` portrait adaptation and skips `compact` registration. Without PSRAM, the video canvas is optional and basic interaction is retained under memory pressure. Strapping pins (GPIO4/5/8/9) are documented in `boards/schema/chips.json`.

## Building

Activate ESP-IDF v6.1.1 and run from the repository root with an empty or non-existent output directory:

```sh
python3 tools/tirtc_sources.py fetch esp32c6-idf6.1   # fetch once
. tools/activate_esp_idf.sh
python3 tools/build.py --board waveshare-esp32-c6-touch-amoled-1-8-v2 --out <OUT_DIR>
```

The application binary is `<OUT_DIR>/build/xiaotai_app.bin`.

Once fetched into git-ignored `tirtc-sdk/esp32c6-idf6.1`, the build auto-detects TiRTC and layers [`sdkconfig.tirtc`](../../../firmware/esp-idf/common/chips/esp32c6/sdkconfig.tirtc) (`CONFIG_LIBC_NEWLIB=y`, `CONFIG_FREERTOS_HZ=1000`, matching `StaticTask_t=336`).

Use `--tirtc-dir <DIR>` for a custom location. To explicitly disable TiRTC and build a local-only image, pass `--tirtc-dir ""` (space plus empty quotes, avoiding PowerShell stripping `--tirtc-dir=`).

## Testing

```sh
python3 tools/tests/test_generate_3_0_config.py -k waveshare_c6
python3 tools/run_3_0_host_tests.py -R "live_screen_portrait|c6_amoled|co5300"
```

### 3.0 Internal RAM Strategy and Historical Static Ledger

Because ESP32-C6 has no PSRAM (512 KB shared internal SRAM), `3.0` applies the following internal-memory controls:

- **CO5300 strip and IRAM savings**: `board.json` sets `transfer_pixels=1472` (4 rows; HAL + LVGL strips combined ≤ 6 KiB); `esp32c6/sdkconfig.defaults` enables `-Os`, `CONFIG_SPI_FLASH_ROM_IMPL=y`, and `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=6`, and disables `ESP_WIFI_IRAM_OPT`, `ESP_WIFI_RX_IRAM_OPT`, `ESP_WIFI_EXTRA_IRAM_OPT`, `ESP_WIFI_SLP_IRAM_OPT`, `ESP_PHY_IRAM_OPT`, and `SPI_MASTER_ISR_IN_IRAM`.
- **On-demand MQTT and compact framework**: `CONFIG_XIAOTAI_PORT_MQTT_PAYLOAD_ON_DEMAND=y`, `CONFIG_XIAOTAI_FRAMEWORK_COMPACT_SUBSCRIBERS=y`, and `CONFIG_XIAOTAI_UI_DRAW_GUARD=y`.
- **AI burst playback queue**: `core/media/src/pipeline.h` sizes `BURST_BYTES_INTERNAL` to 400 ms on PSRAM-less targets (3,200 `uint16_t` slots = **6,400 B / 6.25 KiB**).
- **Contact book limit**: `XIAOTAI_DESK_CONTACTS_MAX` defaults to 16 on PSRAM-less boards (16 devices + 16 WeChat contacts, ~8.8 KB static RAM; tunable 16–64 at ~550 B per extra entry).

### Historical records

The table below is an early static link ledger from 2026-12-25 (ESP-IDF 6.1.1, `-Os`). The two columns came from different commits; differences are not solely due to TiRTC and do not measure `v3.0.0-rc.6` runtime headroom:

| Item | No TiRTC (bytes) | With TiRTC (bytes) | Notes |
|---|---|---|---|
| App image `xiaotai_app.bin` | 1,929,760 | 2,303,248 | `factory` partition `0xff0000` (88% / 86% free) |
| Flash code & rodata | 1,832,280 | 2,205,126 | Includes ~230 KB CJK glyphs; TiRTC lib 273,800 |
| Internal RAM: `.data` + `.bss` | 15,579 + 85,056 = 100,635 | 16,219 + 111,360 = 127,579 | TiRTC lib 2,777; adapter 6,152 |
| Internal RAM: IRAM code | 81,752 | 81,754 | Code and data share internal SRAM on C6 |
| Internal RAM total | 182,387 / 452,112 (40.3%) | 209,333 / 452,112 (46.3%) | 269,725 / 242,779 B left for heap, stacks, and Wi-Fi |

Runtime voice sessions additionally require session task stacks, command buffers, audio stacks/buffers, and TiRTC threads; verify actual online headroom on hardware with `AT+MEM`.

## Troubleshooting

- **Black screen**: Inspect serial boot logs for init errors. Panel and touch resets are driven by TCA9554 (`0x20`); if the expander does not ACK, downstream peripherals cannot start.
- **Horizontal shift or edge artifacts**: Verify `gap_x=16` (visible area starts at column 16).
- **Touch unresponsive or misaligned**: Confirm the board is V2 (CST820 at I2C0 `0x15`); V1 uses a different controller and address. Use the UI diagnostics in [AT.md](AT.md) (AT+UI for 368x448 and current page, AT+UI PERF for flush timing and `+UI-TOUCH` `failed_reads` / `stack_free`).
- **No audio**: Verify TCA9554 (`0x20`) P7 PA enable and local audio logs first to separate hardware from network issues.
- **Image fails to boot**: Single `factory` slot has no dual-slot rollback; hold BOOT (GPIO9) while plugging in USB to enter download mode and re-flash.

## Validation Status and Known Limitations

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) (build 1000) passed build and host checks. Hardware validation of the rebuilt release image is pending.

### Historical records

- `v3.0.0-rc.6` (build 6) is compiled and host-package verified, **pending hardware validation**. Voice tests remain **skipped** on 3.0 release candidates; do not assume voice session availability on current 3.0 builds. `boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json` remains `status: bring-up`.
- Explicitly disabling TiRTC (`--tirtc-dir ""`) disables AI chat and calls. Without PSRAM, record both largest contiguous free block and minimum free internal RAM when checking headroom.
- Cloud OTA is disabled by default in 3.0 shared builds, and the single `factory` slot has no automatic OTA rollback.
- Only the first 16 device contacts and 16 WeChat contacts (in platform order) are kept by default. Omitted contacts cannot be dialed from this board; omitted devices can still call in and display their device ID.
- Hardware validation must cover cold-boot strapping behavior with the 100 nF capacitor on GPIO9, display edges and wake-from-sleep, CST820 touch orientation and continuous polling, online `AT+MEM` headroom, and silicon revision / flash JEDEC ID / USB VID:PID readback.
