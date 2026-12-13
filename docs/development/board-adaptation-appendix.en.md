# Board adaptation technical specification appendix

[中文](board-adaptation-appendix.md) · [English](board-adaptation-appendix.en.md)

This appendix is the line inventory for the [technical specification](board-adaptation-proposal.en.md). The baseline is `tangeai/xiaotai` at `179ac7f`.

Line numbers, conditions, and the following source line are facts. The class is a judgment used to choose which field a migration changes.

## Search scope

- A search of `product/` for `szpi_board_`, `cores3_`, `p4_video_`, and `xiaotai_board_` returned 0 hits.
- First-party `.c`, `.h`, and `.inc` files under `platforms/esp-idf` contain 128 `CONFIG_IDF_TARGET_` lines. The same search under `espressif__*` returned 0 hits.
- `platforms/` contains 11 `szpi_board_` lines, listed below.
- `platforms/beken` contains 70 `xiaotai_board_` lines, listed below.
- `cmp` of the LCKFB project `components/starter_media/src/starter_media.c` and `platforms/esp-idf/components/starter_media_s3/starter_media.c` exited 0. The P4 copy of that file is different, so this appendix does not merge the P4 copy into the S3 inventory. This appendix lists the `platforms/` copy only.

## Chip-branch counts

| File | Lines | Layout | Capability | Resource | Chip |
| --- | --- | --- | --- | --- | --- |
| starter_product.c | 66 | 20 | 20 | 12 | 14 |
| starter_runtime.c | 28 | 3 | 21 | 0 | 4 |
| starter_tirtc.c | 21 | 0 | 10 | 0 | 11 |
| starter_console.c | 4 | 0 | 0 | 0 | 4 |
| starter_script_profile.c | 1 | 0 | 0 | 0 | 1 |
| starter_tirtc.h | 1 | 0 | 1 | 0 | 0 |
| starter_runtime.h | 2 | 1 | 1 | 0 | 0 |
| starter_media.h | 2 | 0 | 1 | 0 | 1 |
| starter_media.c | 1 | 0 | 1 | 0 | 0 |
| starter_aquarium.inc | 1 | 0 | 0 | 0 | 1 |
| app_main.c | 1 | 0 | 0 | 0 | 1 |
| total | 128 | 24 | 55 | 12 | 37 |

The four named files are `starter_product.c` 66, `starter_runtime.c` 28, `starter_tirtc.c` 21, and `starter_console.c` 4. The other 9 lines are the last seven files. The total is 128, matching the next table.

## CONFIG_IDF_TARGET_ classification

The replacement column names a `xiaotai_board_t` field, or says to stay in the platform layer. A "next line" in the reason is source text after that `#if`.

| File | Line | Condition | Class | Replacement | Reason |
| --- | --- | --- | --- | --- | --- |
| esp-idf/main/app_main.c | 129 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | P4 calls `esp_wifi_get_mac`; the other branch calls `esp_read_mac`. MAC reads stay in the platform layer. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 320 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `static bool s_call_camera_enabled;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 344 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_call_camera_enabled = false;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 352 | #if CONFIG_IDF_TARGET_ESP32S3 | capability | camera / encoded_camera / capability bit | The next line is `static bool s_profile_requested_camera;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 525 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_product_snapshot.call_camera_enabled = s_call_camera_enabled;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1121 | #if CONFIG_IDF_TARGET_ESP32P4 | layout | layout_profile | `remote_video_initial_rotation` picks the initial angle from the chip. Read layout_profile. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1354 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | `on_tirtc_video` is compiled only on P4. The frame callback stays in the platform layer. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1444 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | `starter_runtime_set_screen_size` is compiled only on S3. Read the display binding size. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1461 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | capability bits; chip_model stays in the platform layer | The whole capability JSON is split by chip. `chip_model` is line 1593 and stays in the platform layer. Codecs and rotation become capability bits and layout_profile. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1514 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | whether camera is NULL | P4 uses a compile-time profile. From line 1517, S3 changes the profile when the camera is unavailable. Test the camera pointer. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1549 | #if CONFIG_IDF_TARGET_ESP32S3 | capability | camera / encoded_camera / capability bit | The next line is `s_profile_requested_camera = camera_available;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1553 | #if CONFIG_IDF_TARGET_ESP32P4 | layout | layout_profile | The logged rotation angles are fixed by chip. Read layout_profile. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1564 | #if CONFIG_IDF_TARGET_ESP32S3 | capability | camera / encoded_camera / capability bit | The next line is `static void service_camera_profile_change(int64_t current_ms)`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1593 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The OTA `chip_model` string is `ESP32-P4` on P4 and `ESP32-S3` on the other ESP target. Leave it in the platform layer. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1863 | #if !CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `video = video && s_call_wechat && starter_media_camera_available();`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1868 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_call_camera_enabled = video;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1924 | #if !CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_call_video = s_call_video && s_call_wechat;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 2102 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_call_camera_enabled = false;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 2480 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `if (s_call_video) configure_remote_video_presentation(data, false);`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 3168 | #if !CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `if (!wechat \\|\\| !starter_media_camera_available()) return false;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 3670 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_call_camera_enabled = false;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 3693 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `if (s_call_video) configure_remote_video_presentation(payload, false);`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 3872 | #if !CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_call_video = s_call_video && starter_media_camera_available();`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 3875 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_call_camera_enabled = s_call_video;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 4690 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `case EVENT_CALL_CAMERA:`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 4760 | #if CONFIG_IDF_TARGET_ESP32S3 | capability | camera / encoded_camera / capability bit | The next line is `service_camera_profile_change(current_ms);`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 4824 | #elif CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The P4 branch calls `starter_recognition_init` and installs a different TiRTC callback set. Loading stays in the platform layer. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 4833 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | `.on_video = on_tirtc_video` appears only in the P4 callback table. Leave it in the platform layer. |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 5070 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `esp_err_t starter_runtime_call_set_camera_enabled(uint32_t session_generation, bool enabled)`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_media_common/include/starter_media.h | 217 | #if CONFIG_IDF_TARGET_ESP32S3 && CONFIG_STARTER_AQUARIUM | capability | capability bit | The aquarium call-speech declaration requires S3 and `CONFIG_STARTER_AQUARIUM`. Use a capability bit. |
| esp-idf/components/starter_media_common/include/starter_media.h | 239 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer; pass the angle from layout_profile | Only P4 declares `starter_media_set_remote_video_presentation`. The function stays in the platform layer. Pass the angle from layout_profile. |
| esp-idf/components/starter_media_s3/starter_media.c | 1761 | #if CONFIG_IDF_TARGET_ESP32S3 | capability | capability bit, and move the worker count into budget | The next line sets video admission, then `starter_media_workers_commit(..., 4 : 3)`. Admission becomes a capability bit. The worker count becomes budget. This row is classed as capability. |
| esp-idf/components/starter_console/src/starter_console.c | 238 | #if CONFIG_IDF_TARGET_ESP32S3 | chip | stay in the platform layer | The S3 task-sample names include `board_audio_tx` and `taskLVGL`. The console task table stays in the platform layer. |
| esp-idf/components/starter_console/src/starter_console.c | 278 | #if CONFIG_IDF_TARGET_ESP32S3 | chip | stay in the platform layer | The next line is `TaskHandle_t handles[TASK_SAMPLE_COUNT];`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_console/src/starter_console.c | 618 | #if CONFIG_IDF_TARGET_ESP32S3 | chip | stay in the platform layer | Only S3 compiles `command_audio_control`. The debug command stays in the platform layer. |
| esp-idf/components/starter_console/src/starter_console.c | 1240 | #if CONFIG_IDF_TARGET_ESP32S3 | chip | stay in the platform layer | Only S3 registers `audio-control`. The debug command stays in the platform layer. |
| esp-idf/components/starter_runtime/src/starter_aquarium.inc | 185 | #if CONFIG_IDF_TARGET_ESP32S3 | chip | stay in the platform layer | The aquarium visitor motion is wrapped in the S3 macro. This round leaves it in the platform layer because it still depends on that chip's script runtime. |
| esp-idf/components/starter_runtime/include/starter_runtime.h | 234 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | capability bit | Declares `starter_runtime_call_set_camera_enabled`. Same capability as `starter_runtime.c` line 5070. |
| esp-idf/components/starter_runtime/include/starter_runtime.h | 248 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | Declares `starter_runtime_set_screen_size`. Same layout entry as `starter_runtime.c` line 1444. |
| esp-idf/components/starter_product/src/starter_script_profile.c | 12 | #if !CONFIG_IDF_TARGET_ESP32S3 \|\| CONFIG_FREERTOS_SMP | chip | stay in the platform layer | The condition is `!CONFIG_IDF_TARGET_ESP32S3 \|\| CONFIG_FREERTOS_SMP`, and the next declaration is `pxCurrentTCBs`. The scheduler hook stays in the platform layer. |
| esp-idf/components/starter_tirtc/include/starter_tirtc.h | 172 | #if CONFIG_IDF_TARGET_ESP32S3 | capability | capability bit | Declares `starter_tirtc_set_video_admission`. Same capability gate as `starter_tirtc.c` line 598. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 27 | #if CONFIG_IDF_TARGET_ESP32P4 && CONFIG_STARTER_PIPELINE_DIAGNOSTICS | chip | stay in the platform layer | Only the P4 diagnostics build checks `StaticSemaphore_t`. The ABI assert stays in the platform layer. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 38 | #if CONFIG_IDF_TARGET_ESP32S3 | chip | stay in the platform layer | S3 asserts `StaticTask_t == 100`. This is the TiRTC ABI. Leave it in the platform layer. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 41 | #elif CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | P4 asserts `StaticTask_t == 340`. This is the TiRTC ABI. Leave it in the platform layer. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 131 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `static atomic_uint s_debug_video_submit_state; /* 0=run, 1=pause, 2=wait IDR */`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 139 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `atomic_store(&s_debug_video_submit_state, 0);`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 147 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `if (!starter_tirtc_connected() \\|\\| starter_tirtc_mode() != STARTER_TIRTC_CALL)`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 166 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `return atomic_load(&s_debug_video_submit_state);`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 175 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `return atomic_load(&s_debug_video_submit_skipped);`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 184 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `if (starter_tirtc_mode() != STARTER_TIRTC_CALL) return true;`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 232 | #if CONFIG_IDF_TARGET_ESP32P4 && CONFIG_STARTER_PIPELINE_DIAGNOSTICS | chip | stay in the platform layer | The next line is `static void sdk_transport_log(const char *format, va_list args)`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 512 | #if !CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `if (mode == STARTER_TIRTC_VOIP) return;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 598 | #if CONFIG_IDF_TARGET_ESP32S3 | capability | camera / encoded_camera / capability bit | The next line is `static bool (*s_video_admission)(starter_tirtc_mode_t mode);`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 617 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `\\|\\| mode == STARTER_TIRTC_CALL`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 707 | #if CONFIG_IDF_TARGET_ESP32S3 | capability | camera / encoded_camera / capability bit | The next line is `static int s3_on_subscribe_video(tirtc_conn_t connection, uint8_t stream_id)`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 728 | #if CONFIG_IDF_TARGET_ESP32S3 | capability | camera / encoded_camera / capability bit | The next line is `.on_subscribe_video = s3_on_subscribe_video,`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 838 | #if CONFIG_IDF_TARGET_ESP32P4 && CONFIG_STARTER_PIPELINE_DIAGNOSTICS | chip | stay in the platform layer | The next line is `tgtrp_set_log_callback(sdk_transport_log);`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 1122 | #if !CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `&& mode != STARTER_TIRTC_VOIP`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 1173 | #if CONFIG_IDF_TARGET_ESP32S3 | capability | camera / encoded_camera / capability bit | The next line is `if (!video_admitted()) return false;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 1180 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `\\|\\| mode == STARTER_TIRTC_CALL`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 1306 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `&& mode != STARTER_TIRTC_VOIP`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 1318 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `if (ret >= 0 && mode == STARTER_TIRTC_VOIP) {`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 22 | #if CONFIG_IDF_TARGET_ESP32P4 | layout | layout_profile | The next line is `#include "icon_big.h"`. Only P4 compiles the large icon. Select it from layout_profile. |
| esp-idf/components/starter_product/src/starter_product.c | 65 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | P4 includes `display_driver.h`, `p4_video.h`, and `bsp/display.h`; the other branch includes `board_display.h`. Header choice stays in the platform layer. |
| esp-idf/components/starter_product/src/starter_product.c | 88 | #if CONFIG_IDF_TARGET_ESP32P4 | layout | display binding width and height | Compile-time `LCD_H_RES 480` and `LCD_V_RES 320`. Runtime 800×480 is a separate test in `product_x` from line 659. Use the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 274 | #if !CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line stores `esp_lcd_panel_io_handle_t`. The SDK handle stays in the platform layer. |
| esp-idf/components/starter_product/src/starter_product.c | 322 | #if !CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The reduced feedback-tone state is compiled only off P4. Enable it from the display mode or budget. |
| esp-idf/components/starter_product/src/starter_product.c | 340 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `static int64_t s_call_rotation_hint_hide_ms;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 366 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `static bool s_previous_call_camera_enabled;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 463 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `static lv_obj_t *s_call_camera_button;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 502 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | platform calls display.set_backlight | P4 calls `bsp_display_brightness_set`. The BSP call stays in the platform layer. Product code uses `display.set_backlight` or `set_awake`. |
| esp-idf/components/starter_product/src/starter_product.c | 659 | #if CONFIG_IDF_TARGET_ESP32P4 | layout | display binding width and height | `product_x` uses `display_driver_width/height` to separate 800×480 from the 480×320 size named in the comment. Use the binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 781 | #if !CONFIG_IDF_TARGET_ESP32P4 | layout | layout_profile | The next line is `static const lv_font_t *product_ui_font(void)`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 864 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `static lv_timer_t *s_video_timer;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 950 | #if !CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The next line is `if (s_display_mode != S3_DISPLAY_FULL) return;`. Resource use or a reduced-display path. Read budget, or the display mode that budget selects. |
| esp-idf/components/starter_product/src/starter_product.c | 961 | #if CONFIG_IDF_TARGET_ESP32P4 | layout | layout_profile | The next line is `product_y(36)`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 1053 | #if !CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The next line is `if (s_display_mode != S3_DISPLAY_FULL) break;`. Resource use or a reduced-display path. Read budget, or the display mode that budget selects. |
| esp-idf/components/starter_product/src/starter_product.c | 1111 | #if !CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The next line is `if (s_display_mode != S3_DISPLAY_FULL) break;`. Resource use or a reduced-display path. Read budget, or the display mode that budget selects. |
| esp-idf/components/starter_product/src/starter_product.c | 1494 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `} else if (action == ACTION_CALL_CAMERA) {`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 1607 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | The next line is `lv_obj_set_ext_click_area(button, 2);`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 1704 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | The next line is `lv_obj_set_pos(button, 264, 186);`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 1722 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | The next line is `lv_obj_set_pos(dot, (lv_coord_t)(11 + i * 10), 21);`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 1746 | #if CONFIG_IDF_TARGET_ESP32P4 | layout | layout_profile | The next line is `static const lv_img_dsc_t s_wechat_call_icon_big = {`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 1762 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | The next line is `lv_obj_set_pos(button, 264, 134);`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 1778 | #if CONFIG_IDF_TARGET_ESP32P4 | layout | layout_profile | The next line is `if (xiaotai_wechat_call_use_big(display_driver_height())) {`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 1799 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | The next line is `lv_obj_set_pos(button, 2, 0);`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 1880 | #if !CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The next line is `static void play_reduced_feedback_tone(void)`. Resource use or a reduced-display path. Read budget, or the display mode that budget selects. |
| esp-idf/components/starter_product/src/starter_product.c | 1918 | #if !CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The next line is `if (atomic_exchange(&s_reduced_feedback_tone, false) && ring_kind == CALL_RING_NONE) {`. Resource use or a reduced-display path. Read budget, or the display mode that budget selects. |
| esp-idf/components/starter_product/src/starter_product.c | 2071 | #if CONFIG_IDF_TARGET_ESP32P4 | layout | layout_profile | The next line is `uint16_t zoom = (uint16_t)(256 * display_driver_height() / 240);`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 2266 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | The next line is `lv_obj_set_size(tap, 248, 160);`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 2351 | #if CONFIG_IDF_TARGET_ESP32P4 | layout | layout_profile | The next line is `lv_img_set_pivot(canvas, 0, 0);`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 2536 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | The next line is `const int key_x = 14, key_y = 59, step_x = 98, step_y = 40;`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 2678 | #if !CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `static bool s_contact_video_visible;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 2694 | #if !CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_contact_video_visible = contact_video_available();`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 2720 | #if !CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `if (!s_contact_video_visible) {`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 2758 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_call_camera_button = make_button(screen, "摄像头已开", 116, 184, 88, 42,`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 2806 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `const char *source = product->call_video`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 2829 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `label_set_text_if_changed(s_call_status_label, incoming ? "来电" :`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 2847 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `set_object_visible(s_call_camera_button, active && product->call_video);`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 2869 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `if (product->call_video) {`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 3121 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | The next line is `const int tabs_y = 40; /* Clear the enlarged back target, including tolerance. */`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 3283 | #if !CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The next line is `if (s_display_mode != S3_DISPLAY_FULL) return;`. Resource use or a reduced-display path. Read budget, or the display mode that budget selects. |
| esp-idf/components/starter_product/src/starter_product.c | 3300 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | Direct call to `p4_video_ui_reset`. The video object stays in the platform layer. |
| esp-idf/components/starter_product/src/starter_product.c | 3352 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_call_camera_button = NULL;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 3488 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | The next line is `static void draw_dot_mouth(uint32_t columns, lv_coord_t x, lv_coord_t y)`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 3780 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | The next line is `dots = s_page == PAGE_HOME_FACE && s_face_default_ai && !s_face_tag_active;`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 3853 | #if CONFIG_IDF_TARGET_ESP32S3 | layout | layout_profile | The next line is `draw_dot_mouth(columns, geometry.mouth_x, geometry.mouth_y);`. Coordinates, type size, icon, or rotation. Read layout_profile and the display binding size. |
| esp-idf/components/starter_product/src/starter_product.c | 3977 | #if !CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The next line is `static lv_obj_t *s_light_labels[4];`. Resource use or a reduced-display path. Read budget, or the display mode that budget selects. |
| esp-idf/components/starter_product/src/starter_product.c | 4102 | #if !CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `if (s_page == PAGE_CONTACT_DETAIL && s_contact_video_visible != contact_video_available())`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 4273 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_call_rotation_hint = 0U;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 4290 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `\\|\\| product.call_camera_enabled != s_previous_call_camera_enabled`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 4297 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_call_rotation_hint = 0U;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 4320 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `if (s_call_rotation_hint_hide_ms != 0 &&`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 4719 | #if CONFIG_IDF_TARGET_ESP32P4 | capability | camera / encoded_camera / capability bit | The next line is `s_previous_call_camera_enabled = product.call_camera_enabled;`. Whether a camera, call video, or page capability exists. Test camera, encoded_camera, or a capability bit. |
| esp-idf/components/starter_product/src/starter_product.c | 4742 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `product_video_timer_sync();`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_product/src/starter_product.c | 4768 | #if !CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The next line is `static void (*s_previous_render_monitor)(lv_disp_drv_t *, uint32_t, uint32_t);`. Resource use or a reduced-display path. Read budget, or the display mode that budget selects. |
| esp-idf/components/starter_product/src/starter_product.c | 4928 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `static void product_video_timer_sync(void)`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_product/src/starter_product.c | 4960 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | Calls `display_driver_init`. The P4 display driver stays in the platform layer. Product code receives the LVGL binding. |
| esp-idf/components/starter_product/src/starter_product.c | 4974 | #if !CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | S3 `start_lvgl_port` uses the `esp_lcd` handles. Leave it in the platform layer. |
| esp-idf/components/starter_product/src/starter_product.c | 5031 | #if !CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The S3 full-frame canvas configuration is this branch. It is a PSRAM canvas budget. Read budget. |
| esp-idf/components/starter_product/src/starter_product.c | 5069 | #if !CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The next line is `product_render_probe_install(s_display);`. Resource use or a reduced-display path. Read budget, or the display mode that budget selects. |
| esp-idf/components/starter_product/src/starter_product.c | 5078 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `render_page();`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_product/src/starter_product.c | 5087 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `(void)lv_timer_create(product_tick, 100, NULL);`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_product/src/starter_product.c | 5099 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | Only P4 creates the `call_ring` task. It is not established as layout or capability. Leave it in the platform layer and check the S3 ringtone path before moving it. |
| esp-idf/components/starter_product/src/starter_product.c | 5111 | #if !CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `static void unregister_s3_view(void)`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_product/src/starter_product.c | 5219 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `ESP_RETURN_ON_ERROR(display_hardware_init(), TAG, "display hardware");`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_product/src/starter_product.c | 5266 | #if CONFIG_IDF_TARGET_ESP32P4 | chip | stay in the platform layer | The next line is `ESP_LOGI(TAG, "XiaoTai P4 UI ready: %ux%u touch, audio/video contacts, sleep=%s",`. A chip or SDK interface difference. Leave it in the platform layer. |
| esp-idf/components/starter_product/src/starter_product.c | 5283 | #if CONFIG_IDF_TARGET_ESP32P4 | resource | budget | The next line is `return s_started;`. Resource use or a reduced-display path. Read budget, or the display mode that budget selects. |

## LCKFB symbols

The 11 `szpi_board_` lines under `platforms/` are below. Line 277 is a type. The other 10 are calls. The migration removes the prefix from all 11.

| File | Line | Kind | Replacement | Note |
| --- | --- | --- | --- | --- |
| esp-idf/components/starter_product/src/starter_product.c | 277 | type | display | Stores `szpi_board_display_t`. Replace it with the display binding. |
| esp-idf/components/starter_product/src/starter_product.c | 506 | call | display.set_awake | `szpi_board_display_set_awake`. |
| esp-idf/components/starter_product/src/starter_product.c | 4966 | call | display.bind_lvgl | `szpi_board_display_init`. Init remains after board.init. |
| esp-idf/components/starter_product/src/starter_product.c | 5158 | call | inputs.close | `szpi_board_display_release_touch`. The draft folds touch release into input close. |
| esp-idf/components/starter_product/src/starter_product.c | 5177 | call | board.deinit | `szpi_board_display_deinit`. |
| esp-idf/components/starter_media_s3/starter_media.c | 635 | call | power.set_amplifier | `szpi_board_power_amplifier`. |
| esp-idf/components/starter_media_s3/starter_media.c | 1625 | call | board.init | `szpi_board_init`. |
| esp-idf/components/starter_media_s3/starter_media.c | 1626 | call | audio | `szpi_board_audio_adapter`. |
| esp-idf/components/starter_media_s3/starter_media.c | 1749 | call | camera | `szpi_board_camera_adapter`. |
| esp-idf/components/starter_media_s3/starter_media.c | 1800 | call | gap | `szpi_board_i2c_bus`. The common header has no I2C handle. The bus stays inside board init. |
| esp-idf/components/starter_media_s3/starter_media.c | 1811 | call | gap | `szpi_board_select_lcd`. The draft has no runtime panel-select field. Fold it into display.init, or add a function used only by multi-panel boards. |

## CoreS3 macros

`boards/m5stack/cores3-lite/` renames `szpi_board_*` to `cores3_*` with 21 macros. `platforms/` has no `cores3_` calls.

| File | Line | Macro | Replacement |
| --- | --- | --- | --- |
| boards/m5stack/cores3-lite/board_display.h | 24 | szpi_board_display_init | display.bind_lvgl |
| boards/m5stack/cores3-lite/board_display.h | 25 | szpi_board_display_set_awake | display.set_awake |
| boards/m5stack/cores3-lite/board_display.h | 26 | szpi_board_display_t | xiaotai_board_display_t |
| boards/m5stack/cores3-lite/board_display.h | 27 | szpi_board_display_release_touch | inputs.close |
| boards/m5stack/cores3-lite/board_display.h | 28 | szpi_board_display_deinit | board.deinit |
| boards/m5stack/cores3-lite/board_bus.h | 15 | szpi_board_i2c_bus | gap: bus stays on the board |
| boards/m5stack/cores3-lite/board_bus.h | 16 | szpi_board_init | board.init |
| boards/m5stack/cores3-lite/board_bus.h | 17 | szpi_board_power_amplifier | power.set_amplifier |
| boards/m5stack/cores3-lite/board_bus.h | 18 | szpi_board_power_camera | power.set_camera_power |
| boards/m5stack/cores3-lite/board_bus.h | 19 | szpi_board_select_lcd | gap: panel select stays on the board, or add a field |
| boards/m5stack/cores3-lite/board_adapter.h | 26 | szpi_board_audio_adapter | audio |
| boards/m5stack/cores3-lite/board_adapter.h | 27 | szpi_board_audio_capture | existing audio capture |
| boards/m5stack/cores3-lite/board_adapter.h | 28 | szpi_board_audio_format | existing audio format |
| boards/m5stack/cores3-lite/board_adapter.h | 29 | szpi_board_audio_init | audio prepare inside board.init |
| boards/m5stack/cores3-lite/board_adapter.h | 30 | szpi_board_audio_play | existing audio play |
| boards/m5stack/cores3-lite/board_adapter.h | 31 | szpi_board_audio_ready | existing audio ready |
| boards/m5stack/cores3-lite/board_adapter.h | 32 | szpi_board_audio_set_muted | existing audio mute |
| boards/m5stack/cores3-lite/board_adapter.h | 33 | szpi_board_audio_set_volume | existing audio volume |
| boards/m5stack/cores3-lite/board_adapter.h | 34 | szpi_board_camera_adapter | camera |
| boards/m5stack/cores3-lite/board_adapter.h | 35 | szpi_board_camera_init | camera prepare inside board.init |
| boards/m5stack/cores3-lite/board_adapter.h | 36 | szpi_board_camera_stop | existing camera stop |

## P4 hardware symbols

`starter_product.c` has 7 `p4_video_` hits: line 67 is an include, line 658 is a comment, and the other 5 are calls. `display_driver_` and `bsp_display_brightness_set` are listed separately. These symbols stay in the platform layer. Product code receives the binding, size, and backlight.

| Line | Symbol | Kind | Replacement |
| --- | --- | --- | --- |
| 67 | p4_video.h | include | stay in the platform layer |
| 658 | p4_video.c | comment | no migration |
| 503 | bsp_display_brightness_set | call | display.set_backlight |
| 664 | display_driver_width/height | call | display binding size |
| 665 | display_driver_height | call | display binding size |
| 667 | display_driver_width | call | display binding size |
| 671 | display_driver_height | call | display binding size |
| 691 | display_driver_width/height | call | display binding size |
| 762 | display_driver_width | call | display binding size |
| 1508 | p4_video_rotate_remote_clockwise | call | layout_profile rotation; function stays in the platform layer |
| 1779 | display_driver_height | call | display binding size |
| 2074 | display_driver_height | call | display binding size |
| 2353 | display_driver_height | call | display binding size |
| 3301 | p4_video_ui_reset | call | stay in the platform layer |
| 4932 | p4_video_ui_active | call | stay in the platform layer |
| 4941 | p4_video_ui_tick | call | stay in the platform layer |
| 4954 | p4_video_ui_tick | call | stay in the platform layer |
| 4961 | display_driver_handles_t | type | stay in the platform layer |
| 4962 | display_driver_init | call | display.bind_lvgl |
| 5268 | display_driver_width | call | display binding size |
| 5269 | display_driver_height | call | display binding size |

## BK symbols

The 70 `xiaotai_board_` lines under `platforms/beken` follow. Kind marks a call, a definition, a type, or a label. Gap rows say `gap` in the replacement column.

| File | Line | Kind | Replacement | Note |
| --- | --- | --- | --- | --- |
| platforms/beken/src/xiaotai_headless_ui.c | 26 | call | board.init 之后设置 indicator | The indicator struct only has set. Fold init into board.init. |
| platforms/beken/src/xiaotai_headless_ui.c | 72 | call | indicator.set | Two-color switch, matching the existing MGKFB arguments. |
| platforms/beken/src/xiaotai_onboard_audio.c | 9 | label | 不迁移 | A log tag, with no call. |
| platforms/beken/src/xiaotai_onboard_audio.c | 53 | call | power.set_amplifier(false) | Turns the amplifier off. |
| platforms/beken/src/xiaotai_onboard_audio.c | 64 | call | power.set_amplifier 的板内步骤 | The common header has no prepare field. The board finishes it before enabling the amplifier. |
| platforms/beken/src/xiaotai_onboard_audio.c | 88 | call | power.set_amplifier(true) | Enables the amplifier when playback starts. |
| platforms/beken/src/xiaotai_onboard_audio.c | 101 | call | power.set_amplifier(false) | Disables the amplifier when playback stops. |
| platforms/beken/src/xiaotai_onboard_audio.c | 123 | definition | audio | The format function is defined in the platform file. |
| platforms/beken/src/xiaotai_onboard_audio.c | 126 | definition | audio | Returns the existing audio format. |
| platforms/beken/src/xiaotai_onboard_audio.c | 191 | call | power.set_amplifier | The mute branch uses the amplifier idle path. |
| platforms/beken/src/xiaotai_onboard_audio.c | 192 | call | power.set_amplifier | Toggles the amplifier from the mute state. |
| platforms/beken/src/xiaotai_onboard_audio.c | 195 | definition | audio | The adapter is defined in platforms/beken/src/xiaotai_onboard_audio.c, not under boards/. |
| platforms/beken/src/xiaotai_onboard_audio.c | 197 | definition | audio | The static adapter table. |
| platforms/beken/src/xiaotai_onboard_audio.c | 213 | definition | audio | Prompt-audio definition. Keep the existing audio adapter and add no field. |
| platforms/beken/src/xiaotai_onboard_audio.c | 217 | call | power.set_amplifier 的板内步骤 | Amplifier prepare before a prompt starts. |
| platforms/beken/src/xiaotai_onboard_audio.c | 226 | call | power.set_amplifier(true) | The prompt enables the amplifier. |
| platforms/beken/src/xiaotai_onboard_audio.c | 227 | call | audio 现有 stop | The platform file calls its own stop function. |
| platforms/beken/src/xiaotai_onboard_audio.c | 233 | definition | audio | Prompt-audio write definition. |
| platforms/beken/src/xiaotai_onboard_audio.c | 241 | definition | audio | Prompt-audio request-stop definition. |
| platforms/beken/src/xiaotai_onboard_audio.c | 247 | definition | audio | Prompt-audio stop definition. |
| platforms/beken/src/xiaotai_onboard_audio.c | 249 | call | power.set_amplifier(false) | Disables the amplifier when the prompt stops. |
| platforms/beken/src/xiaotai_onboard_audio.c | 255 | call | power.set_amplifier(false) | Powers the amplifier off after the prompt. |
| platforms/beken/src/xiaotai_key_input.c | 17 | call | inputs.read_pressed | The current call reports the released level. The draft uses pressed level, so the board inverts it. |
| platforms/beken/src/xiaotai_key_input.c | 37 | call | inputs.open | Button open. |
| platforms/beken/src/xiaotai_key_input.c | 40 | call | inputs.read_pressed | Key sample in a log line. |
| platforms/beken/src/xiaotai_key_input.c | 41 | call | inputs.read_pressed | Third-key sample in a log line. |
| platforms/beken/src/xiaotai_eyes_ui.c | 40 | call | display.eyes_present | Whether both eyes are present. |
| platforms/beken/src/xiaotai_eyes_ui.c | 56 | call | display，kind 为 EYES | Fold init into the display binding after board.init. |
| platforms/beken/runtime/src/xiaotai_touch.c | 17 | type | inputs.read_touch | A parameter type, with no call. |
| platforms/beken/runtime/src/xiaotai_touch.c | 32 | type | inputs.read_touch | A local variable type. |
| platforms/beken/runtime/src/xiaotai_touch.c | 33 | call | inputs.read_touch | Reads a touch point. |
| platforms/beken/runtime/src/xiaotai_touch.c | 47 | call | inputs.open | Opens touch. |
| platforms/beken/runtime/src/xiaotai_touch.c | 57 | call | inputs.close | Closes touch. |
| platforms/beken/runtime/src/xiaotai_button.c | 23 | call | inputs.read_pressed | Released level becomes pressed level, inverted inside the board. |
| platforms/beken/runtime/src/xiaotai_button.c | 33 | call | inputs.read_pressed | Another sample of the same button. |
| platforms/beken/runtime/src/xiaotai_button.c | 90 | call | inputs.open | Button open. |
| platforms/beken/runtime/src/xiaotai_ui.c | 582 | call | 缺口 | A check before flush. It does not move onto xiaotai_board_t. |
| platforms/beken/runtime/src/xiaotai_ui.c | 618 | call | 缺口 | A BK frame submit. Build the LVGL binding before removing it from the product path. |
| platforms/beken/runtime/src/xiaotai_ui.c | 635 | call | 缺口 | A check before flush. |
| platforms/beken/runtime/src/xiaotai_ui.c | 687 | call | 缺口 | Direct frame submit. It does not move onto xiaotai_board_t. |
| platforms/beken/runtime/src/xiaotai_ui.c | 828 | call | 缺口 | A check before flush. |
| platforms/beken/runtime/src/xiaotai_ui.c | 887 | call | 缺口 | Direct frame submit. |
| platforms/beken/runtime/src/xiaotai_ui.c | 898 | call | display.bind_lvgl | Today this initializes the panel directly. Product code receives the binding. |
| platforms/beken/runtime/src/xiaotai_ui.c | 906 | call | probe | Panel probe. A required miss fails init. |
| platforms/beken/runtime/src/xiaotai_ui.c | 940 | call | 缺口 | A check before a partial update. |
| platforms/beken/runtime/src/xiaotai_ui.c | 957 | call | 缺口 | Direct frame submit. |
| platforms/beken/runtime/src/xiaotai_ui.c | 970 | call | 缺口 | Frame generation does not move onto xiaotai_board_t. |
| platforms/beken/runtime/src/xiaotai_ui.c | 976 | call | 缺口 | Partial submit stays inside the platform. |
| platforms/beken/runtime/src/xiaotai_ui.c | 987 | call | 缺口 | A check before flush. |
| platforms/beken/runtime/src/xiaotai_ui.c | 1018 | call | 缺口 | Direct frame submit. |
| platforms/beken/runtime/src/xiaotai_ui.c | 1026 | call | 缺口 | A check before flush. |
| platforms/beken/runtime/src/xiaotai_ui.c | 1043 | call | 缺口 | Direct frame submit. |
| platforms/beken/runtime/src/xiaotai_ui.c | 1445 | call | display.set_backlight | Backlight switch. |
| platforms/beken/runtime/src/xiaotai_ui.c | 1450 | call | display.set_backlight(true) | Turns the backlight on. |
| platforms/beken/runtime/src/xiaotai_touch_policy.c | 7 | type | inputs.read_touch | Parameter type of the policy function. |
| platforms/beken/runtime/src/xiaotai_audio.c | 55 | type | audio | Holds the existing adapter pointer. |
| platforms/beken/runtime/src/xiaotai_audio.c | 215 | call | audio 现有 write | Prompt-audio write. |
| platforms/beken/runtime/src/xiaotai_audio.c | 228 | call | audio 现有 start | Prompt-audio start. |
| platforms/beken/runtime/src/xiaotai_audio.c | 247 | call | audio 现有 stop | Prompt-audio stop. |
| platforms/beken/runtime/src/xiaotai_audio.c | 283 | call | audio 现有 request_stop | Requests the prompt to stop. |
| platforms/beken/runtime/src/xiaotai_audio.c | 1283 | call | audio | Gets the existing adapter. |
| platforms/beken/runtime/src/xiaotai_audio.c | 1291 | type | audio | A local format variable. |
| platforms/beken/runtime/src/xiaotai_audio.c | 1307 | call | audio 现有 is_valid | Keeps the existing format check. |
| platforms/beken/runtime/src/xiaotai_audio.c | 1800 | call | audio | Gets the adapter again. |
| platforms/beken/runtime/src/xiaotai_audio.c | 1819 | call | audio | Gets the adapter again. |
| platforms/beken/runtime/include/xiaotai_touch_policy.h | 24 | type | inputs.read_touch | A parameter declaration in the header. |
| platforms/beken/runtime/src/xiaotai_video.c | 71 | call | encoded_camera，回调留在平台层 | reserve takes a BK callback type. The common header only has start, stop, and request_keyframe. Fold reserve into the board steps before start. |
| platforms/beken/runtime/src/xiaotai_video.c | 203 | call | encoded_camera.start | Starts the encoded stream. |
| platforms/beken/runtime/src/xiaotai_video.c | 236 | call | encoded_camera.request_keyframe | Requests a keyframe. |
| platforms/beken/runtime/src/xiaotai_video.c | 252 | call | encoded_camera.stop | Stops the encoded stream. |

## Manifest facts for the five boards

| Board | Manifest id | migration.stage | Interaction | Layout | board_model | Hardware evidence |
| --- | --- | --- | --- | --- | --- | --- |
| LCKFB S3 | `lckfb-esp32s3` | platform-project | touch-full | compact | same as the id, CMake line 3 | evidence is still the firmware project's hardware-ir.json |
| CoreS3 | `m5stack-cores3-lite` | board-adapter | touch-full | compact | `m5stack-esp32s3-cores3-lite`, CMake line 3 | `boards/m5stack/cores3-lite/hardware-ir.json` |
| P4 | `waveshare-esp32p4-touch-lcd-43c-v10` | platform-project | touch-full | large | `waveshare-p4-4.3`, CMake line 3 | evidence is still the firmware project's hardware-ir.json |
| LCKFB BK | `lckfb-bk7258` | platform-project | touch-full | compact | same as the id, `ap/CMakeLists.txt` line 4 | the manifest has no hardware_ir; evidence is the firmware probe report |
| MGKFB | `mgkfb-bk7258` | board-adapter | eyes-key | compact | same as the id, `ap/CMakeLists.txt` line 4 | `docs/boards/mgkfb-bk7258/hardware-ir.json` |

On CoreS3 and P4, the `board.json` `id` and `XIAOTAI_BOARD_MODEL` are different strings. `xiaotai_board_t.id` uses the manifest id.

## P4 main directories absent from the source list

`platforms/esp-idf/waveshare_p4/component_sources.cmake` lines 15–18 name only `display_driver.c`, `camera_pipeline.c`, and `media_governor.c` from `main/`. The table is the physical `.c` lines on `179ac7f` that are absent from that list. The grade is not checked against build output.

| Directory | Files | Lines |
| --- | --- | --- |
| `application` | 12 | 8528 |
| `connectivity` | 2 | 2635 |
| `protocols` | 9 | 12957 |
| `services` | 26 | 23164 |
| `debug` | 2 | 1156 |
| Total excluding `ui/` | 51 | 48440 |
| `ui/` | 11 | 267629 |

Do not delete these directories before `compile_commands.json` exists.
