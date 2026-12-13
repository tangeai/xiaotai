# XiaoTai board adaptation architecture proposal

[中文](board-adaptation-proposal.md) · [English](board-adaptation-proposal.en.md)

**Status: proposal. Not implemented.** Directory boundaries, keeping the existing project directories during migration, and `tools/build.py` as the only new dispatch entry still follow [Architecture](../../ARCHITECTURE.en.md) and [AGENTS.md](../../AGENTS.md). This document does not change those rules.

The baseline is `tangeai/xiaotai` `main` `586f662` (2026-12-12). Xiaozhi means the public repository `78/xiaozhi-esp32` at `main` `458be77` (2026-12-13). The C3 comparison uses the public repository `tangeai/xiaotai-esp32` at `main` `781dcd4` (2026-12-11).

Evidence is source, CMake, and manifests. Whether the P4 units are actually compiled was not rechecked with a compilation database. This document does not include a full build or hardware validation.

## Conclusion

XiaoTai does not copy Xiaozhi's "`Board` base class plus one C++ subclass per board". The main repository already has `product/`, `platforms/common`, `boards/<vendor>/<board>/board.json`, and `tools/build.py`.

Two pieces are missing: one board object, and common interfaces for the screen, input, power, and indicators. Without them, shared components call the LCKFB `szpi_board_*` symbols directly, and CoreS3 aliases those symbols with macros.

Layout and capability differences are also written as chip tests, so a peripheral change edits shared code.

The rule is: product code sees capabilities, and the board assembles peripherals into those capabilities. A peripheral change edits `boards/` and, when needed, a device driver. It does not edit `product/` or `platforms/`.

## Current state and evidence

### Skeleton already in place

- `product/` owns sessions, intents, and view-model state. It is C and can be tested on the host.
- `platforms/common/include` already has audio, camera, button, and four-line text-display interfaces. The audio and camera adapters provide `is_valid`. Those headers do not include SDK headers.
- Five `board.json` files declare variants, interaction profiles, layouts, and peripherals. In `boards/schema/board.schema.json`, `target` is `esp32s3`, `esp32p4`, `bk7258`, or `bk7259`. `esp32c3` is absent.
- `product/interaction/profiles.json` defines four interaction profiles: `touch-full`, `display-key`, `headless-key`, and `eyes-key`. The five registered boards use `touch-full` or `eyes-key`.
- Each of the three ESP `main/CMakeLists.txt` files includes `platforms/esp-idf/main/CMakeLists.txt`. That file compiles the shared `app_main.c` and depends on the `starter_*` components.
- There is no `drivers/` directory at the repository root. [Architecture](../../ARCHITECTURE.en.md) names that directory for reusable drivers. The P4 project's `main/drivers/` is inside the firmware tree, not that root directory.

### Manifest stage and hardware evidence

| Board | `migration.stage` | `hardware-ir.json` |
| --- | --- | --- |
| `m5stack-cores3-lite` | `board-adapter` | `boards/m5stack/cores3-lite/hardware-ir.json` |
| `mgkfb-bk7258` | `board-adapter` | `docs/boards/mgkfb-bk7258/hardware-ir.json` |
| `lckfb-esp32s3` | `platform-project` | `firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/hardware-ir.json` |
| `waveshare-esp32p4-touch-lcd-43c-v10` | `platform-project` | `firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/hardware-ir.json` |
| `lckfb-bk7258` | `platform-project` | The manifest has no `evidence.hardware_ir` |

LCKFB S3 board code is already under `boards/lckfb/esp32s3/` (`board_adapter.c`, `board_display.c`, `board_button.c`). Its hardware-evidence file is still in the firmware project.

### Shared code still calls LCKFB symbols

`platforms/esp-idf/components/starter_product/src/starter_product.c` uses five `szpi_board_*` symbols: `szpi_board_display_t`, `szpi_board_display_init`, `szpi_board_display_set_awake`, `szpi_board_display_release_touch`, and `szpi_board_display_deinit`.

The S3 media implementation `platforms/esp-idf/components/starter_media_s3/starter_media.c` uses six symbols: `szpi_board_init`, `szpi_board_audio_adapter`, `szpi_board_camera_adapter`, `szpi_board_i2c_bus`, `szpi_board_select_lcd`, and `szpi_board_power_amplifier`.

The LCKFB copy at `components/starter_media/src/starter_media.c` has the same contents and is compiled by that project's CMake. CoreS3 compiles the file under `platforms/` directly.

CoreS3 macros point those symbols at its own functions. `boards/m5stack/cores3-lite/board_adapter.h` has 11, `board_bus.h` has 5, and `board_display.h` has 5. They include `#define szpi_board_audio_adapter cores3_audio_adapter` and `#define szpi_board_display_t cores3_display_t`.

### Layout and capabilities are written as chip tests

The counts below are source lines that contain `CONFIG_IDF_TARGET_`. A line is counted once.

| File | Lines |
| --- | --- |
| `platforms/esp-idf/components/starter_product/src/starter_product.c` | 66 |
| `platforms/esp-idf/components/starter_runtime/src/starter_runtime.c` | 28 |
| `platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c` | 21 |

A spot check of `starter_product.c` shows two kinds of branch. One is layout and capability: the 320×240 design grid is scaled by display height only on P4, and the call-page camera switch and rotation hint are wrapped in `CONFIG_IDF_TARGET_ESP32P4`.

The other belongs in the platform layer, such as the P4 BSP display, hosted Wi-Fi, and H.264 hardware encode. `starter_tirtc.c` also static-asserts the TiRTC ABI per chip. That is a platform contract, not a product decision.

### Much of the P4 project `main/` tree is absent from the source list

`XIAOTAI_P4_PROJECT_MEDIA_SRCS` in `platforms/esp-idf/waveshare_p4/component_sources.cmake` lists only three files under that project's `main/`:

- `drivers/display/display_driver.c`
- `media/camera_pipeline.c`
- `media/media_governor.c`

`services` appears only as an include directory. The `.c` files in `application`, `connectivity`, `protocols`, `services`, and `debug` total 48,440 lines and are not in that source list. `ui/` is not in the list either. This reading comes from CMake. It was not rechecked with a compilation database.

### Project wrappers and capability fields

Outside Espressif-managed components, the LCKFB S3 `components/` directory has 10 directories. They `include` CMake files under `platforms/` or `boards/`. They are not symlinks.

The directories that contain only `CMakeLists.txt` are `platform_client`, `runtime_config`, `starter_button`, `starter_console`, `starter_runtime`, and `wifi_manager`.

`starter_media`, `starter_product`, `starter_voice`, and `starter_tirtc` also carry project sources, assets, or Kconfig. The P4 project adds `p4_hardware`, `tirtc_sdk`, and the display BSP.

`capabilities` in `board.json` cannot be derived completely from `peripherals`. Peripheral fields are display, touch, camera, microphone, and speaker. `aec`, `buttons`, and `wifi-hosted` appear in the capability array and not in the peripheral fields.

### How the client reports the board

Capability reports and OTA checks include `board_model`, taken from each project's `XIAOTAI_BOARD_MODEL`. That string is not the manifest `id`.

P4 reports `waveshare-p4-4.3` while its id is `waveshare-esp32p4-touch-lcd-43c-v10`. CoreS3 reports `m5stack-esp32s3-cores3-lite` while its id is `m5stack-cores3-lite`.

LCKFB S3, LCKFB BK7258, and MGKFB BK7258 use the same string on both sides. Which field the server uses to select firmware is not evidenced in this repository and is unverified.

### C3 is not in the main repository

The main repository has no C3 board, and the schema has no `esp32c3`. `tangeai/xiaotai-esp32` has a current Xmini C3 at `boards/xmini/c3-v3`.

Its `docs/开发板/Xmini-C3.md` says the board is an ESP32-C3 with no PSRAM, that this board uses only ESP-IDF 6.0.2 (not the 5.5 or 6.1 lines), and that TiRTC is the bundled 2.5.0 Mini library. ESP projects in the main repository use ESP-IDF 6.1.1.

That repository has no `mz28` directory under `boards/`. `tests/test_native_build_entry.py` asserts that `mz28-ai-ppd` is not in the board list and that a dry-run does not succeed. MZ28 is not a second C3 board that can still be built.

`starter_product` links one Chinese font, selected by layout. `ui_font_cn_16.c` is 220,677 lines. `ui_font_cn_24.c` is 361,065 lines.

## Constraints and risks

1. **Thin the projects first. This proposal does not merge them.** [AGENTS.md](../../AGENTS.md) keeps the existing project directories during migration and makes `tools/build.py` the only new dispatch entry. Each board still has its own version file, partition table, sdkconfig, post-build checks, and release paths. Correction: put board code in `boards/`, and leave the project as CMake, sdkconfig, the partition table, and the version. Whether to collapse to one project per chip is a later decision. Only that decision would change the migration-period project-directory rule.
2. **Runtime probing must not change the interaction profile.** `touch-full` requires touch. If touch is missing, the device must not fall back to `display-key`, because the view model would disagree with the manifest. Probe only peripherals marked `optional` in `board.json`, and distinguish "not fitted" from a bus error. Probe in power-sequence order; power the camera before probing it. `tools/check_esp_idf_i2c_driver_family.sh` already rejects a firmware image that links both I2C driver families.
3. **Capability reports stay on the media contract. Do not invent a new contract at runtime.** Media parameters follow the [cross-board policy](../product/MEDIA_CONTRACT.md#跨板策略一致性). Correction: keep reporting against that contract, and add a host test that the contract and the board adapter agree. A missing optional peripheral clears only its capability bit, such as video. Whether the server accepts a capability-bit change for the same board is unverified.
4. **Do not turn the screen interface into a general drawing API.** The product UI uses LVGL. The interface hands over the LVGL display, the touch input device, backlight, and sleep control. Size differences go through `layout_profile`. The existing four-line text display remains for boards that do not use LVGL.
5. **Do not port Xiaozhi's C++ drivers into `drivers/`.** XiaoTai is a C project, and P4 already uses Espressif components. Prefer `esp_codec_dev`, `esp_lcd_*`, `esp_lcd_touch_*`, `esp_io_expander`, `esp32-camera`, and `esp_video`. Use Xiaozhi as a reference for pins and init order. Write C under the root `drivers/` directory only for parts those components do not cover.
6. **C3 cannot link today's `starter_product`.** Xmini C3 has no PSRAM, and `starter_product` depends on LVGL and the Chinese font above. In the other repository that board uses ESP-IDF 6.0.2 and the bundled TiRTC 2.5.0 Mini library. The main repository uses 6.1.1. Whether that library links under 6.1.1 is unverified. Correction: C3 reuses `product/` and the board interface, with a reduced platform implementation. Confirm IDF 6.1.1 and a usable TiRTC C3 library before moving it.
7. **The board interface must cover Beken.** `platforms/common` stays independent of the SDK. The two BK7258 boards already have `board_audio.c`, `board_camera.c`, and related files. They implement the same `xiaotai_board_t`. Otherwise ESP and BK grow two interfaces.
8. **The board object needs a full lifecycle.** `init` is not enough. `suspend`, `resume`, and `deinit` cover sleep, backlight, the amplifier, and camera power. Otherwise power logic stays in shared code.
9. **Keep both `capabilities` and `peripherals`, and check that they agree.** `aec`, `wifi-hosted`, and `buttons` are not peripheral fields, so capabilities cannot be derived from peripherals alone.

## What Xiaozhi does

The comparison repository is `78/xiaozhi-esp32` at `458be77`. The counts below are from that commit. This document does not link a local checkout.

It is one repository and one project. Boards live at `main/boards/<vendor>/<board>/`. The LCKFB S3 directory contains `config.h`, `config.json`, and `lichuang_dev_board.cc`. `config.json` has the board `type`, the chip `target`, and `sdkconfig_append`.

The board class extends a network base and registers with `DECLARE_BOARD`. Among classes in vendor `.cc` files, 151 publicly extend `WifiBoard`, 13 extend `DualNetworkBoard`, and 4 extend `Ml307Board`. A few boards use another network base.

Product code reaches hardware through `Board::GetInstance()`. `Board` declares `GetAudioCodec`, `GetDisplay`, `GetCamera`, `GetLed`, and `GetBacklight`. Network boards add `GetNetwork`.

Device drivers live in shared directories such as `main/audio/codecs`, `main/display`, `main/led`, and `main/boards/common`. Board-specific features are exposed as MCP tools.

`main/boards` has 52 vendor directories, excluding `common`, and 168 `config.json` files. `main/Kconfig.projbuild` has 182 `BOARD_TYPE_*` options. `main/CMakeLists.txt` has 189 `if`/`elseif(CONFIG_BOARD_TYPE_*)` lines.

149 vendor board files call `ToggleChatState`. `EnterWifiConfigMode` appears in 161 files under `main/boards`: 159 under vendor directories and 2 in `boards/common` (the declaration and the implementation). `AddTool` appears in 55 files, 53 of them under vendor directories.

What is worth borrowing: adding a board has one front door; device drivers omit pins and can be reused; a published board id stays stable; `config.json` appends sdkconfig instead of copying the product for every board.

What is not borrowed: board selection is a Kconfig list plus those 189 CMake branches; button logic lives on the board and calls the application directly, so product rules are copied; the `Board` interface is wide, with no separate capability declaration and no hardware-evidence record.

XiaoTai has several products contending for media: H5 viewing, AI, device calls, WeChat calls, and group intercom. It also has four interaction profiles.

Queue behavior for the same product stays the same on every board. A board only overrides the resource budget. That is already required by the [cross-board policy](../product/MEDIA_CONTRACT.md#跨板策略一致性).

## Proposal

### Layers

```mermaid
flowchart TB
    P["product/ runtime<br/>session arbitration, intents, view model"]
    H["platforms/common capability interfaces<br/>audio, camera, display, input, indicators, power"]
    S["platforms/sdk implementation<br/>media pipeline, TiRTC, Wi-Fi, OTA; chip branches allowed"]
    D["device drivers<br/>Espressif components first, then drivers/"]
    B["boards/vendor/board/<br/>board.json + hardware-ir.json + board.c"]
    F["firmware project shell<br/>sdkconfig, partition table, version"]
    P --> H
    S --> H
    B --> H
    B --> D
    F --> S
    F --> B
```

### Draft board object

This struct is not implemented. The names and fields are the proposal, not a current header.

```c
typedef struct {
    const char *id;                                  /* matches board.json id */
    int  (*init)(void);                              /* power sequence, buses, IO expander */
    int  (*suspend)(void);                           /* sleep: backlight, amp, camera power */
    int  (*resume)(void);
    void (*deinit)(void);
    const xiaotai_board_audio_adapter_t  *audio;
    const xiaotai_board_camera_adapter_t *camera;    /* NULL if absent */
    const xiaotai_board_display_t        *display;   /* LVGL display, backlight, sleep; or text/eyes */
    const xiaotai_board_input_t *const   *inputs;    /* keys, knobs, touch; intents only */
    size_t input_count;
    const xiaotai_board_indicator_t      *indicator; /* LED, RGB */
    const xiaotai_board_power_t          *power;     /* battery, charge, amplifier */
    const xiaotai_board_media_budget_t   *budget;    /* buffers, frame-rate cap, memory budget */
} xiaotai_board_t;

const xiaotai_board_t *xiaotai_board(void);          /* one implementation per firmware */
```

Platform and product code reach hardware only through `xiaotai_board()`. A NULL optional member means that capability is absent. ESP and BK implement the same struct.

### Rules

- Product decisions and UI do not branch on the chip. Layout uses `layout_profile`, features use capabilities such as `camera != NULL` and the camera codec, and resources use `budget`. This matches the cross-board policy: the product selects the policy, and the board only overrides the resource budget.
- Keys and touch emit intents. Business state stays in the product runtime. Board code does not switch sessions or pages directly.
- Probe only peripherals marked `optional` in `board.json`. The result does not change the interaction profile. Distinguish "not fitted" from a bus error. Follow the power sequence.
- When the same PCB only changes fitted options, use a variant. When the hardware itself differs, use a new board id.
- Capability reports follow the media contract. A host test checks that the contract and the adapter agree.

## Target shape for adding a board

1. Create `boards/<vendor>/<board>/` with `board.json`, a `hardware-ir.json` that records sources and evidence grade, and `board.c`. `board.c` turns the pin table into driver configuration and then into `xiaotai_board_t`.
2. If no driver exists, use an Espressif component, or add a C driver under the root `drivers/` directory.
3. Add a project shell with sdkconfig, a partition table, and a version, and register it in `tools/build.py`.
4. Pass manifest validation, host tests, a full build, and hardware validation, in that order.
5. Acceptance: adapting this board changes neither `product/` nor `platforms/`. A real new-chip difference still belongs in the platform layer, and that is a different change.

## Migration steps

Each step is its own pull request, with builds and hardware validation for every affected board.

1. Define `xiaotai_board_t` in `platforms/common`, plus the missing display, input, power, and indicator interfaces. Keep the headers independent of the SDK.
2. Implement the object for LCKFB S3 and CoreS3. Change `starter_media` and `starter_product` to use `xiaotai_board()`, and remove the `szpi_board_*` calls and the CoreS3 macro aliases. Move the LCKFB S3 `hardware-ir.json` under `boards/` and update the manifest path.
3. Replace layout and capability chip tests in `starter_*` with `layout_profile` and capability tests. Leave real chip differences in the platform layer. Build all three ESP boards and validate them on hardware.
4. For P4 `main/` code that is absent from the source list: confirm with a compilation database, then delete or archive it, and clean up header dependencies.
5. Connect both BK7258 boards to the same board object.
6. For Xmini C3, assess ESP-IDF 6.1.1 and a TiRTC C3 library before deciding whether to move it into the main repository.
7. Add a check: a pull request that edits `boards/` and also edits `product/` or `platforms/` must explain why. This matches the acceptance rule that a peripheral change does not edit the product or platform layers.
8. Decide later whether to merge projects into one per chip. Until that decision, do not change the rule that keeps project directories during migration.

## Open questions

- How does server-side OTA distinguish boards? The client already sends `board_model`, and that value is not always the manifest `id`. This repository has no evidence for the server's package-selection rule.
- Does the server accept a change in optional capability bits for the same board? For example, dropping video when the same id has no camera fitted.
- Should Xmini C3 move into `tangeai/xiaotai`? That requires ESP-IDF 6.1.1 and a TiRTC C3 library to be confirmed first.
- Should the [AGENTS.md](../../AGENTS.md) rule that keeps project directories during migration change? It needs to change only if projects are merged into one per chip.
