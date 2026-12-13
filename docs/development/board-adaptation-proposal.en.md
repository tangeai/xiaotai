# XiaoTai board adaptation specification

[中文](board-adaptation-proposal.md) · [English](board-adaptation-proposal.en.md)

**Status: technical specification, pending review. Not implemented.** Directory boundaries, keeping project trees during migration, and `tools/build.py` as the only new dispatch entry still follow the [architecture](../../ARCHITECTURE.en.md) and [AGENTS.md](../../AGENTS.md). This document does not change those rules.

The baseline is `tangeai/xiaotai` `main` `179ac7f` (2026-12-13), the squash of the proposal. Against `586f662` that commit only adds the proposal documents. Firmware sources did not change, so the line numbers match the proposal and were counted again on `179ac7f`.

The line inventory, chip-branch classification, and unlisted directory totals are in the [appendix](board-adaptation-appendix.en.md).

## Evidence grades

| Grade | Meaning | Used here for |
| --- | --- | --- |
| Source | Repository path and line, command can be repeated | Coupling, `CONFIG_IDF_TARGET_`, manifests, `board_model` |
| Build output | `compile_commands.json` or an equivalent compile list | Not produced this round. See below |
| Server source | `tange-ai/tirtc-server-example` at `3338823` (2026-12-05) | OTA selection and capability fields |
| Public repo docs | Read from a temporary clone, then deleted | Xmini C3 at `781dcd4` |
| Not rechecked | Counts from `78/xiaozhi-esp32` `458be77` on 2026-12-13 | Xiaozhi comparison totals |
| Not received | The server owner has not replied | Kept beside the code when they disagree |
| Specification | No code yet; this is the interface to implement | Header drafts and the unified lifecycle |

Inferences are separate from facts. A sentence that could not be checked is marked unverified.

## What the build actually compiles

This round could not produce a compilation database. `tools/activate_esp_idf.sh` loads the ESP-IDF 6.1.1 export script for the current product line. That script is not present, and `idf.py` is not on `PATH`.

BK7258 could not be listed either: `arm-none-eabi-gcc` is not on `PATH`. The compile set below is **not rechecked against build output**. It comes from CMake only.

`platforms/esp-idf/waveshare_p4/component_sources.cmake` lines 15–18 put only three files from that project's `main/` on the source list:

- `drivers/display/display_driver.c`
- `media/camera_pipeline.c`
- `media/media_governor.c`

`services` appears only as an include directory (line 24). The `.c` files in the following directories are not on that list. Line counts are physical lines on `179ac7f`:

| Directory | Files | Lines |
| --- | --- | --- |
| `application` | 12 | 8528 |
| `connectivity` | 2 | 2635 |
| `protocols` | 9 | 12957 |
| `services` | 26 | 23164 |
| `debug` | 2 | 1156 |
| Total, excluding `ui/` | 51 | 48440 |
| `ui/` | 11 | 267629 |

This does not prove the linker never pulls them in through another target. Do not delete these directories until `idf.py reconfigure` writes `compile_commands.json`.

## Conclusion

Do not copy Xiaozhi's C++ `Board` subclasses. The main repository already has `product/`, `platforms/common`, `boards/<vendor>/<board>/board.json`, and `tools/build.py`.

What is missing is one `xiaotai_board_t` per firmware, plus SDK-free display, input, power, indicator, and media-budget interfaces. Without them, shared components call LCKFB `szpi_board_*` symbols, and CoreS3 renames those symbols with macros. Layout and capability are also written as `CONFIG_IDF_TARGET_*`.

The rule is unchanged: business code sees capabilities, and the board only assembles peripherals into capabilities. A peripheral change stays in `boards/`.

Real chip differences stay in the platform. Queue overflow policy is not a board budget. That is already required by the [cross-board policy](../product/MEDIA_CONTRACT.md#跨板策略一致性).

## Facts checked on this baseline

- `product/` has no matches for `szpi_board_`, `cores3_`, `p4_video_`, or `xiaotai_board_`. Board symbols are called from `platforms/`.
- First-party sources under `platforms/esp-idf` contain 128 `CONFIG_IDF_TARGET_` lines. Third-party `espressif__*` trees are excluded. The four named files are `starter_product.c` 66, `starter_runtime.c` 28, `starter_tirtc.c` 21, and `starter_console.c` 4. The other 9 are in headers, `starter_media`, `starter_script_profile.c`, `starter_aquarium.inc`, and `app_main.c`. The classification table matches this count.
- `components/starter_media/src/starter_media.c` in the LCKFB project is byte-identical to `platforms/esp-idf/components/starter_media_s3/starter_media.c`. The appendix lists the `platforms/` copy only.
- The repository root has no `drivers/` directory. `boards/schema/board.schema.json` enumerates `esp32s3`, `esp32p4`, `bk7258`, and `bk7259`. It has no `esp32c3`.
- Stage, hardware evidence, `board_model`, and interaction profile for the five boards are in the appendix. MGKFB uses `eyes-key`. The other registered boards use `touch-full`.
- The Chinese fonts are still `ui_font_cn_16.c` at 220677 lines and `ui_font_cn_24.c` at 361065 lines. `starter_product` links one of them, selected by font size.

## Interfaces

The headers below do not exist yet. Names and fields are this specification, not current declarations. Comments follow `xiaotai_board_audio.h`: function pointers, `is_valid`, ownership, and thread.

Common headers include no SDK header. The existing audio, camera, button, and four-line text interfaces stay. Step 1 adds only the missing headers and does not edit `starter_*.c`.

### Call order

Fact: S3 media in `starter_media.c` calls `szpi_board_init` (line 1625), then takes the audio adapter (1626), the camera adapter (1749), I2C (1800), and the LCD select (1811). The amplifier is `szpi_board_power_amplifier` on the playback path (635).

The S3 UI calls `szpi_board_display_init` from `display_hardware_init` (4966), sleeps through `szpi_board_display_set_awake` (506), and on exit calls `release_touch` (5158) and `deinit` (5177). P4 does not use those symbols. It uses `display_driver_init` (4962) and `bsp_display_brightness_set` (503).

Specification: each firmware has one `xiaotai_board()`. The order is below. There is no shared `suspend` today, so steps 4 and 5 are specification, not current behavior.

1. `init` brings up power, buses, and the IO expander. On failure, no other operation is called.
2. Probe only peripherals whose `presence` in `board.json` is `optional`. Results are fitted, not fitted, or bus error. Probing does not change `interaction_profile`.
3. Bind display, inputs, and the indicator on the UI task.
4. The media task starts audio after `init` succeeds, and starts the camera only while that capability is still present.
5. `suspend` stops the camera, then follows the audio header with `request_stop` and `stop`, then sleeps the display and turns the amplifier off. `resume` reverses that order. `suspend` and `resume` are a pair, and only the UI task calls them.
6. `deinit` waits until no read, write, or frame pointer is in flight, then releases buses. The ownership comments on the audio adapter remain in force.

### Header drafts

`platforms/common/include/xiaotai_board_media_budget.h` holds resource numbers only. Whether a full queue drops the new packet or the oldest one is decided by business in `xiaotai_media_policy.h`, not by this struct.

Current profiles are BK `XIAOTAI_MEDIA_PROFILE 1` (`platforms/beken/runtime/src/xiaotai_audio.c` line 20), S3 profile 2 (`starter_media_s3/starter_media.c` line 54), and P4 profile 3 (the P4 project's `starter_media.c` line 55).

```c
typedef struct {
    uint32_t live_rx_ms;          /* multiple of 20; XIAOTAI_LIVE_RX_MS */
    uint32_t uplink_max_age_ms;   /* XIAOTAI_UPLINK_MAX_AGE_MS */
    uint8_t ai_packet_capacity;   /* XIAOTAI_AI_PACKET_CAPACITY, at most 255 */
    uint8_t uplink_slots;         /* XIAOTAI_UPLINK_SLOTS; 0 when BK has no such queue */
    uint8_t media_profile;        /* 1 BK, 2 S3, 3 P4. Identifies a budget, not a business policy */
} xiaotai_board_media_budget_t;
```

`xiaotai_board_budget_is_valid` repeats the constraints at `xiaotai_media_policy.h` lines 25–29: `live_rx_ms` is non-zero and divisible by 20, and the live slot count does not exceed the AI capacity. `uplink_slots == 0` is allowed only on the BK profile.

Display kind keeps BK `frame_buffer_t` and ESP `esp_lcd_*` out of the common header. Opaque pointers are owned by the board until `deinit`. Callers do not free them. Only the UI task may dereference them.

```c
typedef enum {
    XIAOTAI_DISPLAY_LVGL = 1,
    XIAOTAI_DISPLAY_TEXT = 2,
    XIAOTAI_DISPLAY_EYES = 3,
} xiaotai_display_kind_t;

typedef struct {
    uint16_t width;
    uint16_t height;
    uint16_t physical_width;   /* 0 means the same as width */
    uint16_t physical_height;
    void *lv_display;
    void *lv_touch;            /* NULL when there is no touch */
} xiaotai_lvgl_binding_t;

typedef struct {
    void *context;
    xiaotai_display_kind_t kind;
    int (*bind_lvgl)(void *context, xiaotai_lvgl_binding_t *out);
    const xiaotai_board_text_display_t *text;
    int (*eyes_present)(void *context, uint16_t *left, uint16_t *right);
    int (*set_backlight)(void *context, bool on); /* eyes may leave this NULL */
    int (*set_awake)(void *context, bool awake);
} xiaotai_board_display_t;
```

`is_valid`: LVGL requires `bind_lvgl` and non-zero width and height. Text requires the existing four-line `start`, `render`, and `stop`. Eyes require `eyes_present`. Backlight is required for LVGL and optional for eyes.

Inputs only sample. They do not change product state. Buttons keep the existing pressed-level convention. A touch point is valid only until the next `read_touch`. None of the five boards has an encoder in code, so the draft has no encoder field.

```c
typedef enum {
    XIAOTAI_INPUT_BUTTON = 1,
    XIAOTAI_INPUT_TOUCH = 2,
} xiaotai_input_kind_t;

typedef struct {
    void *context;
    const char *name;
    xiaotai_input_kind_t kind;
    int (*open)(void *context);
    void (*close)(void *context);
    bool (*read_pressed)(void *context);
    int (*read_touch)(void *context, uint16_t *x, uint16_t *y, bool *pressed);
} xiaotai_board_input_t;
```

A button requires `read_pressed`. Touch requires `read_touch`. The other pointer is NULL.

Power covers only rails that already exist. No board under `boards/` exposes a battery or charge percentage, so the draft has no fuel-gauge field.

```c
typedef struct {
    void *context;
    int (*set_amplifier)(void *context, bool enabled);
    int (*set_camera_power)(void *context, bool enabled);
} xiaotai_board_power_t;
```

`is_valid` requires at least one function. A NULL pointer means there is no switchable rail.

The indicator matches MGKFB's existing two-color switch. No current function sets PWM or extra colors, so there is no brightness channel.

```c
typedef struct {
    void *context;
    int (*set)(void *context, bool red, bool green);
} xiaotai_board_indicator_t;
```

An H.264 camera does not fit the existing `xiaotai_board_camera_adapter_t`. That adapter's `is_valid` requires `acquire` and `release`, and the frame format is only JPEG or RGB565.

BK `board_camera.h` uses `bk_dvp_callback_t`, which cannot appear in a common header. The board `.c` file keeps SDK types private and exports only the lifecycle.

```c
typedef struct {
    void *context;
    int (*start)(void *context);
    void (*stop)(void *context);
    int (*request_keyframe)(void *context);
} xiaotai_board_encoded_camera_t;
```

`start` and `stop` are required. `request_keyframe` is optional. JPEG cameras keep the existing adapter. Both pointers may be NULL. One non-NULL pointer must not stand in for the other kind.

Probe result:

```c
typedef enum {
    XIAOTAI_PROBE_PRESENT = 1,
    XIAOTAI_PROBE_ABSENT = 2,
    XIAOTAI_PROBE_BUS_ERROR = 3,
    XIAOTAI_PROBE_NOT_APPLICABLE = 4,
} xiaotai_probe_status_t;

typedef struct {
    xiaotai_probe_status_t camera;
} xiaotai_board_probe_t;
```

A required peripheral that fails makes `init` fail. It is not reported as `ABSENT`. An `optional` part that is not fitted is `ABSENT`. A bus that answers with an error is `BUS_ERROR`.

The board object assembles these pointers. A non-NULL `audio` must pass the existing `xiaotai_board_audio_adapter_is_valid`. `camera` does the same.

```c
typedef struct {
    const char *id; /* board.json id, not board_model */
    int (*init)(void);
    int (*suspend)(void);          /* both NULL, or both non-NULL, with resume */
    int (*resume)(void);
    void (*deinit)(void);
    const xiaotai_board_audio_adapter_t *audio;
    const xiaotai_board_camera_adapter_t *camera;
    const xiaotai_board_encoded_camera_t *encoded_camera;
    const xiaotai_board_display_t *display;
    const xiaotai_board_input_t *const *inputs;
    size_t input_count;
    const xiaotai_board_indicator_t *indicator;
    const xiaotai_board_power_t *power;
    const xiaotai_board_media_budget_t *budget;
    int (*probe)(xiaotai_board_probe_t *out); /* NULL when nothing is optional */
} xiaotai_board_t;

const xiaotai_board_t *xiaotai_board(void);
```

`xiaotai_board_is_valid` requires a valid `id`, `init`, `deinit`, and `budget`. When `input_count > 0`, `inputs` is non-NULL and every entry passes the input check.

### Whether the five boards fit

| Field | LCKFB S3 | CoreS3 | P4 | LCKFB BK7258 | MGKFB BK7258 |
| --- | --- | --- | --- | --- | --- |
| `audio` | Adapter exists in `board_adapter.c` | Same, via macros | Static `s_p4_audio_adapter` in the project, no board getter | Adapter is built in `platforms/beken`; the board owns amplifier GPIO | Same split as LCKFB BK |
| `camera` | JPEG/RGB adapter | Same | Not applicable | Not applicable | Not applicable |
| `encoded_camera` | Not applicable | Not applicable | H.264 pipeline under project `main/media` | DVP lifecycle in `board_camera.h` | Same, camera is optional |
| `display` | LVGL through `esp_lcd` handles | Same | `display_driver_init`, 800×480 | `flush` uses a BK frame type | Eyes `eyes_present`, 160×160×2 |
| `inputs` | Touch lives in the display struct; buttons are separate | Same; manifest has no `buttons` capability | Touch plus `board_button` | `xiaotai_board_touch_*` and keys | No touch; keys plus eyes |
| `indicator` | No function; pointer is NULL | Same | Same | Same | `board_indicator_set(red, green)` |
| `power` | Amplifier and camera power in `board_bus.h` | `cores3_board_camera_power` and the amplifier macro | Backlight is in the BSP, not this struct | Amplifier GPIO | Compare the MGKFB amplifier before filling this in |
| `budget` | Profile 2 | Profile 2 | Profile 3 | Profile 1, `uplink_slots` 0 | Profile 1 |

Gaps. Implementation must not pretend these are already covered:

- P4 and both BK encoded cameras carry SDK types today. The common struct takes only the lifecycle. Frame callbacks stay in the platform.
- BK color-panel `flush` and `generation` are the platform's pixel submit. They do not move up into `xiaotai_board_t`. Product code receives the LVGL binding. If a BK UI does not go through LVGL, that is a gap. This round sees `xiaotai_ui.c` call `flush` directly, so step 2 must create the LVGL binding before deleting `flush`.
- Whether the MGKFB amplifier shares the LCKFB BK GPIO functions in `board_audio.c` was not compared line by line. That is unverified and must be done before step 2.
- There is no fuel gauge, encoder, or PWM lamp. Do not add empty fields just to look symmetric.
- The `board.json` `id` and the reported `board_model` are not the same string. The object's `id` is the manifest id. The reported string still comes from each project's `XIAOTAI_BOARD_MODEL`.

## Server

Device strings:

| Board | Manifest `id` | `XIAOTAI_BOARD_MODEL` | Where it is set |
| --- | --- | --- | --- |
| LCKFB S3 | `lckfb-esp32s3` | `lckfb-esp32s3` | `firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/components/starter_runtime/CMakeLists.txt` line 3 |
| CoreS3 | `m5stack-cores3-lite` | `m5stack-esp32s3-cores3-lite` | Same file name in the CoreS3 project, line 3 |
| P4 | `waveshare-esp32p4-touch-lcd-43c-v10` | `waveshare-p4-4.3` | Same file name in the P4 project, line 3 |
| LCKFB BK | `lckfb-bk7258` | `lckfb-bk7258` | `firmware/beken/bk7258/lckfb-bk7258-xiaotai/ap/CMakeLists.txt` line 4 |
| MGKFB | `mgkfb-bk7258` | `mgkfb-bk7258` | Same file name in the MGKFB project, line 4 |

ESP puts that macro into the capability JSON and the OTA request. The OTA request is `starter_runtime.c` lines 1589–1598. It sends `board_model`, `firmware_family`, `chip_model`, and the version.

P4's `chip_model` is `ESP32-P4`. Other ESP targets send `ESP32-S3`. That request has no `hw_rev`. The BK client hardcodes `chip_model` to `BK7258` at `platforms/beken/runtime/src/xiaotai_platform_client.c` line 1293.

Server evidence is `tange-ai/tirtc-server-example` commit `3338823`, not this repository.

- Selection is `selectRelease` in `thing-connect/internal/ota/ota.go` (lines 197–236). A candidate must match `board_model`, `chip_model`, and `firmware_family`. A non-empty release `hw_rev` must also match the request. The comparison uses version and build number. It does not read capability bits.
- `Check` in the same file (lines 247–255) turns the chosen release into a download URL.
- `withoutNoVideo` in `thing-connect/internal/deviceprofile/profile.go` (lines 105–114) deletes `no_video` before storing the snapshot.
- `thing-connect/voip-server/tirtcapi/voip_media.go` line 36 allows `up_video_mt` to be `h264`, `h265`, `mjpeg`, or `none`.

So OTA distinguishes packages by `board_model`, chip, and firmware family, not by capability bits. Reporting `none` for video on the same board model is in the allow list. Whether the server team treats that as a stable policy has not been answered. If the owner disagrees with the code, keep both statements.

S3 already sends a profile without video when the camera is unavailable (`starter_runtime.c` lines 1517–1542). The P4 profile is a compile-time constant (lines 1461–1489) and has no such probe. That is a capability branch, not an OTA key.

## Xmini C3

Evidence is public `tangeai/xiaotai-esp32` `main` `781dcd4` (2026-12-11, `release: v0.5.5`). This round cloned it, read it, and did not build it.

- Board path `boards/xmini/c3-v3`. `sdkconfig.board` lines 1–3 set target `esp32c3` and 16 MB flash. That file does not enable SPIRAM. The board guide says there is no PSRAM, the SSD1306 is a 128×64 monochrome panel without touch, and only ES8311 is enabled. The partition table has no OTA slot.
- The build docs require ESP-IDF 6.0.2, commit `7101770dc6db2667b3c477cc31365dd1acd6db4e`. There is no 5.5 line and no 6.1 line.
- The TiRTC contract `components/tirtc_sdk/variants/xmini/lib/contract.json` sets `idf_version` to `6.0.2`, `sdk_version` to `2.5.0-mini-idf6-validation`, and `static_task` to 96. `production_ready` and `hardware_tested` are both false. The main tree asserts `StaticTask_t` is 100 on S3 and 340 on P4 (`starter_tirtc.c` lines 38–43). That prebuilt library's contract does not allow linking it into the main tree's 6.1.1. This round did not try the link.
- `tests/test_native_build_entry.py` asserts `mz28-ai-ppd` is retired. Do not describe MZ28 as a second current C3 board.
- That repository also contains other product directories. This specification evaluates Xmini only. Those directories are not missing main-tree boards. Whether they match the main tree is unverified.

Adoption: `product/` session logic can be reused, because it is host-tested C and the UI lives in platform `starter_product`. C3 must not compile `starter_product` or the two Chinese font files.

The panel needs a full monochrome frame. The existing four-line text interface does not cover a 128×64 framebuffer. That is a gap. Audio can use the mono adapter. Camera pointers stay NULL.

The platform remains a separate 6.0.2 project until a TiRTC library is rebuilt for the C3 ABI and `production_ready` is true. Until then, do not add C3 to the main schema.

## Xiaozhi comparison

The comparison repository is `78/xiaozhi-esp32` at `458be77`. The totals of 52 vendor directories, 168 `config.json` files, 182 `BOARD_TYPE_*` options, 189 CMake board branches, and the file counts for `ToggleChatState`, `EnterWifiConfigMode`, and `AddTool` were taken on 2026-12-13.

This round did not clone that repository again, so those totals were not rechecked.

The conclusions that do not depend on the totals still hold: adding a board has one front door, device drivers do not contain pin maps, the board id stays stable, and sdkconfig is extended by a config file.

What not to copy is Kconfig board selection, board code calling business logic directly, and the lack of a separate capability declaration.

## Migration

Each step is its own pull request. This file describes the steps. This pull request does not change code. Rollback is reverting that pull request. A step with no behavior change is not flashed.

### Step 1: common headers and the host contract only

This step can be handed to an implementer as written. Do not change `firmware/`, `boards/*/board.json`, `starter_*.c`, or build scripts.

Edit these files:

- Add `platforms/common/include/xiaotai_board.h`
- Add `xiaotai_board_display.h`, `xiaotai_board_input.h`, `xiaotai_board_power.h`, `xiaotai_board_indicator.h`, and `xiaotai_board_media_budget.h`
- Put the encoded-camera type in `xiaotai_board.h` or in `xiaotai_board_encoded_camera.h`, not in both
- Extend `tests/driver/test_board_driver_contracts.c`
- Register the existing `tools/tests/test_board_driver_contracts.py` in `tools/check.sh`. That script already compiles and runs the C file, and `check.sh` does not call it yet

Red-green order follows [testing](../../tests/README.md):

1. Call `xiaotai_board_is_valid` and the display, input, power, indicator, and budget checks from the C contract before the headers exist. The host compile must fail.
2. Add the headers from this draft until `python3 tools/tests/test_board_driver_contracts.py` passes.
3. Cover NULL, a kind that does not match its function pointers, only one of `suspend` and `resume`, a budget that is not aligned to 20 ms, and both camera pointers being NULL.
4. Add a text scan of the new headers that rejects `esp_`, `freertos`, `driver/`, `components/`, and `bk_`.
5. Add the Python test to `tools/check.sh`, then run `bash tools/check.sh`. Step 1 does not require a firmware build. There is no hardware item.

Acceptance: the contract test passes; no existing `.c` file includes the new headers; `git diff` does not touch `firmware/` or manifests. The pull request is about eight files.

Rollback: delete the new headers and revert the test registration. There is no device behavior, so the previous firmware does not need to be flashed.

### Later steps

2. LCKFB S3 and CoreS3 provide `xiaotai_board()`. `starter_media_s3/starter_media.c` and `starter_product.c` call only that object. Delete CoreS3's 21 `szpi_board_*` macros. Move the LCKFB S3 `hardware-ir.json` under `boards/lckfb/esp32s3/` and update the manifest path. Acceptance: the 11 `szpi_board_` calls in the appendix are gone, and both boards still produce the same adapters. Keep `test_cores3_board.py`, `test_s3_display_geometry.py`, and `test_s3_optional_peripherals.py`. Build both ESP boards. On hardware: display, touch, speaker, and microphone; the LCKFB camera is optional and the CoreS3 camera is required. The pull request stays in `boards/lckfb/esp32s3`, `boards/m5stack/cores3-lite`, and those two components.

3. Replace `CONFIG_IDF_TARGET_` lines the appendix classifies as layout, capability, or resource. Lines classified as chip stay in the platform, and the pull request names why each one stays. Split this into three pulls: geometry in `starter_product.c`, capability reporting in `starter_runtime.c`, then video admission in `starter_tirtc.c` that is not an ABI assert. Acceptance: edited lines no longer read `CONFIG_IDF_TARGET_`. Behavior comes from `layout_profile`, whether the camera pointer is NULL, and `budget`. Extend `test_ui_alignment.py`, `test_camera_rotation_report.py`, and `test_s3_display_geometry.py`. Build all three ESP boards. On hardware: the P4 call-page camera button and rotation, and the S3 320×240 pages. Each pull touches one component, so the 66 UI branches are not mixed with TiRTC.

4. Produce the missing P4 `compile_commands.json` before touching `main/` directories that are absent from the source list. Acceptance: after reconfigure, the compile list no longer contains those `.c` files, and the P4 project still links. Build P4. On hardware: boot, display, and camera. Do not delete files before the compile list exists. The pull request may be large, and it deletes unlinked files without changing product behavior.

5. Both BK7258 boards implement the same `xiaotai_board_t`. First check the MGKFB amplifier against LCKFB BK. Acceptance: `platforms/beken` no longer calls board GPIO symbols directly; it reads `xiaotai_board()`. Build both BK boards. On hardware: LCKFB is a color touch panel, MGKFB is eyes and keys, and each camera follows its `presence`. Medium pull request.

6. Xmini C3 does not enter the main repository until a TiRTC library usable on 6.1.1 exists and the monochrome display interface has been added. That later pull is what changes the schema `target` enum. There is no implementation pull for this step now.

7. Add a host check: a pull that edits `boards/` and also edits `product/` or `platforms/` fails unless a note file gives the reason. Register it in `tools/check.sh`. No hardware. Small pull request.

8. Do not merge project directories in the steps above. Change the AGENTS sentence about keeping project directories during migration only in a separate decision to use one project per chip.

## Constraints

1. Projects stay thin shells. Version, partition, sdkconfig, and release paths stay in each project. Pins move into `boards/`.
2. Probing does not change the interaction profile. A missing touch on `touch-full` does not become `display-key`.
3. Capability reports keep the current profile. A missing optional camera only reports an empty video codec or `none`. It does not invent a new media contract.
4. The display interface hands over an LVGL binding, four-line text, or an eye frame. It is not a general drawing API.
5. The root `drivers/` directory still does not exist. Add a C driver only when an official component is not enough. Do not port Xiaozhi's C++.
6. C3 does not link today's `starter_product`. See the contract above.
7. ESP and BK use the same `xiaotai_board_t`. BK SDK types stay in the board `.c` files.
8. The lifecycle includes `suspend` and `resume`. Otherwise backlight and amplifier control stay in shared code.
9. `capabilities` cannot be derived completely from `peripherals`. `aec`, `buttons`, and `wifi-hosted` appear only in the capability array. Keep both fields, and make manifest validation reject contradictions.

## Still open

- Whether the server owner agrees that OTA selects a package only by `board_model`, `chip_model`, `firmware_family`, and optional `hw_rev`, with no capability bits. The code already does this. No reply yet.
- Whether a call path always accepts `up_video_mt` of `none` for the same `board_model`. `none` is on the allow list. Whether product code depends on the deleted `no_video` field has no reply yet.
- Whether Xmini moves into the main repository. While TiRTC is bound to 6.0.2 and `production_ready` is false, this specification says no.
- Whether to change the rule that keeps project directories during migration. This specification says not now.
- Whether P4 `main/` sources absent from CMake are still compiled by a target this review did not read. Not rechecked against build output.
- Whether the MGKFB and LCKFB BK amplifier implementations match. Unverified.
