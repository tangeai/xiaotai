# XiaoTai Documentation Hub

[中文](README.md) · [English](README.en.md)

Welcome to the Tange XiaoTai documentation map. Whether you are flashing a board for the first time, diagnosing serial or Wi-Fi issues, or porting new hardware to the 3.0 seven-layer architecture, jump straight to the right section below.

## Quick start

For a first run, follow the path [Root README](../README.en.md) → [Board catalog](boards/README.en.md) → [Firmware downloads](downloads.en.md) → your board guide. Boards using the same chip do not automatically share images; always verify the exact model and PCB revision first.

- [Root README](../README.en.md): 60-second overview, release channel routing, and quick flashing steps.
- [Firmware downloads](downloads.en.md) lists [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) (Latest) for ten boards, SHA-256 digests, flashing precautions and the five-board 2.x archive.
- [Board catalog](boards/README.en.md): compare chips, memory, peripherals, capabilities, and validation scope across all registered boards.
- [2.x to 3.0 migration guide](migration/2.x-to-3.0.en.md): board ID mappings, NVS backup, partition changes, and rollback steps.
- [Glossary](glossary.en.md): audio/video codecs, AEC (acoustic echo cancellation), firmware identities, and hardware terms.

### Board guides at a glance

| Chip family | Board and role | Board ID | Guide |
|---|---|---|---|
| ESP32-S3 | LCKFB ShiZhanPai ESP32-S3 (2.x legacy project) | `lckfb-esp32s3` | [Board guide](boards/lckfb-esp32s3/README.en.md) |
| ESP32-S3 | LCKFB ShiZhanPai ESP32-S3 (3.0 shared project) | `lckfb-szpi-esp32s3` | [Board guide (Chinese)](boards/lckfb-szpi-esp32s3/README.md) |
| ESP32-S3 | M5Stack CoreS3-Lite (K128-Lite / ILI9342C) | `m5stack-cores3-lite` | [Board guide](boards/m5stack-cores3-lite/README.en.md) |
| ESP32-P4 | Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (PCB V1.0) | `waveshare-esp32p4-touch-lcd-43c-v10` | [Board guide](boards/waveshare-esp32p4-touch-lcd-43c-v10/README.en.md) |
| ESP32-P4 | Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5 | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | [Board guide (Chinese)](boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md) |
| ESP32-C6 | Waveshare ESP32-C6-Touch-AMOLED-1.8 (V2) | `waveshare-esp32-c6-touch-amoled-1-8-v2` | [Board guide (Chinese)](boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.md) |
| ESP32-C3 | Xmini-C3 V3 (monochrome OLED) | `xmini-c3-v3` | [Board guide (Chinese)](boards/xmini-c3-v3/README.md) |
| ESP32-S31 | Espressif ESP-Mosaico (app-slot flash only) | `espressif-esp-mosaico-v3` | [Board guide (Chinese)](boards/espressif-esp-mosaico-v3/README.md) |
| BK7258 | LCKFB ShiZhanPai BK7258 (3.0 shared + 2.x stable) | `lckfb-bk7258` | [Board guide](boards/lckfb-bk7258/README.en.md) |
| BK7258 | MGKFB BK7258 AI Toy Board (dual-eye displays) | `mgkfb-bk7258` | [Board guide](boards/mgkfb-bk7258/README.en.md) |
| RV1106 Linux | Luckfox Pico Ultra W (Buildroot Linux) | `luckfox-pico-ultra-w` | [Board guide](boards/luckfox-pico-ultra-w/README.en.md) · [USB setup](../boards/luckfox/pico-ultra-w/flash.en.md) |

## Troubleshooting and serial diagnostics

Start from the symptom below and then check the Troubleshooting section of your board guide. Always redact Wi-Fi passwords, device credentials, and local paths before sharing logs.

| Symptom | What to check first | Reference |
|---|---|---|
| No serial port / cannot enter download mode | Use a data cable, close other serial monitors, and follow the board's BOOT/RESET sequence | Your board guide's Flashing & Troubleshooting |
| No hotspot / captive portal fails to load | Check whether the firmware enables the AP portal. [Mosaico S31](boards/espressif-esp-mosaico-v3/README.en.md) disables it by default. Check saved networks or Vibe Mode. On [Luckfox RV1106](boards/luckfox-pico-ultra-w/README.en.md), select Wi-Fi on screen. With the portal enabled, listen for the local voice prompt when the hotspot is ready. Join `XiaoTai-XXXX`, disable cellular fallback and open `http://192.168.6.1` if no page appears. | [Root README first use](../README.en.md#first-use) |
| Binding code invalid or rejected | Verify 2.4 GHz internet connectivity and NTP sync; enter all 6 digits including leading zeros | [Root README first use](../README.en.md#first-use) |
| No audio / one-way video / rotated screen | Check 2.x vs. 3.0 codec and display/camera notes; C6 and Xmini C3 skipped voice tests in rc.4 | Your board guide's Audio/Video & Troubleshooting |
| Upgrade failure / boot loop | Verify full-image vs. app-slot offsets; never flash S31 at `0x0`, and keep P4 4.3" powered during C6 update | [2.x to 3.0 migration guide](migration/2.x-to-3.0.en.md#nvs-backup-partition-changes-and-flashing-safety) |

Keep **3.0 and 2.x serial commands** separate:

- **3.0 firmware**: Always run `AT+HELP` on the running build to see active commands. On BK7258, CP owns UART0; run `ap_cmd xt AT+HELP` (or `ap_cmd xiaotai AT+HELP`) on the CP serial console to forward to AP. Board quick references: [CoreS3-Lite AT (Chinese)](boards/m5stack-cores3-lite/AT.md) and [Waveshare P4 4.3" AT (Chinese)](boards/waveshare-esp32p4-touch-lcd-43c-v10/AT.md).
- **2.x stable firmware**: See [ESP32 and BK7258 serial commands](development/SERIAL_COMMANDS.en.md) and [BK7258 serial supplement](development/BK7258_SERIAL_COMMANDS.en.md) (for matching 2.x builds only; do not assume 3.0 parity).

## Products and interaction

XiaoTai 3.0 keeps mechanism in the core and moves product behavior into declarative `product.json` manifests:

- [Product manifests directory (Chinese)](../products/README.md): explore the four built-in products (`companion`, `doorbell`, `elderly-care`, `voice-companion`) and field semantics.
- [Board capabilities, displays, and interaction (Chinese)](framework/board-capability-and-display-guide.md): how `touch-full`, `display-key`, and `headless-key` adapt to board capabilities.
- [Lua UI extension (Chinese)](../app/lua_ui/README.md) and [Lua API reference (Chinese)](../app/lua_ui/API.md): build custom pages inside the restricted UI-contract sandbox.

> Internal product specifications under `docs/product/` are not listed as primary public user navigation; developer contracts and architecture docs cite them as needed.

## Architecture and porting

- [Architecture and development](../ARCHITECTURE.en.md): layered boundaries, directory guide, session/media lifecycles, and development paths.
- [Framework requirements and reviews (Chinese)](framework/architecture/README.md): 3.0 architecture reviews with the [architecture PRD v2.1 (Chinese)](framework/architecture/prd-framework-architecture.md) as the sole architectural baseline.
- [Architecture decision records (ADR) (Chinese)](adr/README.md): recorded rationale for platform ports, composition root, and governance boundaries.
- [2.x to 3.0 migration guide](migration/2.x-to-3.0.en.md): architecture shift, board ID & project changes, configuration mapping, and rollback workflow.
- [Board capabilities, displays, and interaction (Chinese)](framework/board-capability-and-display-guide.md): manifest authoring and validation steps.
- [Unified chip interface (Chinese)](framework/chip-interface.md) and [Porting a new chip (Chinese)](framework/porting-new-chip.md): step-by-step guide for layer ⑦ ports.
- [Development pitfalls](development/pitfalls.en.md): lasting lifecycle, memory, and regression constraints (note 2.x vs. 3.0 target scope).
- [BK7258 Opus packet loss concealment](development/bk-opus-plc.en.md): host replay and board validation reference for the legacy BK7258 Opus path.
- [Testing and hardware validation](../tests/README.en.md): host regression tests, coverage gates, and hardware-in-the-loop evidence rules.

## Contributing

- [Contributing](../CONTRIBUTING.en.md): environment setup, branching & PR workflow, testing, documentation, and release gates.
- [Repository agent rules (Chinese)](../AGENTS.md) and [Architecture and collaboration (Chinese)](collaboration.md): seven-layer boundaries, anti-drift redlines, cross-layer interface requests, and four-level validation labels.
- [Skill overview (Chinese)](skills/Skill清单与推荐指南总览.md): per-layer review and porting skills.
- [Unified release policy](development/release-policy.en.md): release versioning, asset naming, pre-release, and stable release gates.
- [Licensing and provenance](licensing.en.md) and [Third-party assets](../THIRD_PARTY.en.md): MIT license, DCO sign-off, and third-party notices.

## Documentation scope and maintenance

Public documents are verified in Chinese first and then synced to sibling `*.en.md` files per the [translation scope](../CONTRIBUTING.en.md#public-documentation-and-translation-scope).

Keep local debugging logs under ignored `.local/` directories; keep specifications, provenance, and release evidence in Git per the [retention rules](../CONTRIBUTING.en.md#internal-materials-and-retention).
