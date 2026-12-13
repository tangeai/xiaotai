# 开发板适配技术方案附录

[中文](board-adaptation-appendix.md) · [English](board-adaptation-appendix.en.md)

本附录是[技术方案](board-adaptation-proposal.md)的逐行证据。基线是 `tangeai/xiaotai` 的 `179ac7f`。

行号、条件和下一行源码是事实。归类是判断，用来决定迁移时改哪一个字段。

## 检索范围

- `product/` 中检索 `szpi_board_`、`cores3_`、`p4_video_`、`xiaotai_board_`，命中 0。
- `platforms/esp-idf` 自有 `.c`、`.h`、`.inc` 中，`CONFIG_IDF_TARGET_` 命中 128 行。`espressif__*` 下这次检索命中 0。
- `platforms/` 中 `szpi_board_` 命中 11 行，见下表。
- `platforms/beken` 中 `xiaotai_board_` 命中 70 行，见下表。
- 立创工程 `components/starter_media/src/starter_media.c` 与 `platforms/esp-idf/components/starter_media_s3/starter_media.c` 经 `cmp` 比较，退出码 0。P4 工程的同名文件与这份平台文件内容不同，附录不把 P4 的那份并进 S3 清单。附录只列 `platforms/` 那一份。

## 芯片分支计数

| 文件 | 行数 | 布局 | 能力 | 资源 | 芯片 |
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
| 合计 | 128 | 24 | 55 | 12 | 37 |

四个点名文件是 `starter_product.c` 66、`starter_runtime.c` 28、`starter_tirtc.c` 21、`starter_console.c` 4。其余 9 行在后七个文件。合计 128，与下表行数相同。

## CONFIG_IDF_TARGET_ 逐行归类

替代列写的是 `xiaotai_board_t` 上的字段，或“留在平台层”。理由里的下一行来自该 `#if` 之后的源码。

| 文件 | 行 | 条件 | 归类 | 替代 | 理由 |
| --- | --- | --- | --- | --- | --- |
| esp-idf/main/app_main.c | 129 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | P4 调用 `esp_wifi_get_mac`，另一支调用 `esp_read_mac`。MAC 读取留在平台层。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 320 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `static bool s_call_camera_enabled;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 344 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_call_camera_enabled = false;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 352 | #if CONFIG_IDF_TARGET_ESP32S3 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `static bool s_profile_requested_camera;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 525 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_product_snapshot.call_camera_enabled = s_call_camera_enabled;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1121 | #if CONFIG_IDF_TARGET_ESP32P4 | 布局 | layout_profile | `remote_video_initial_rotation` 按芯片给出初始角度。改为读 layout_profile。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1354 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | `on_tirtc_video` 只在 P4 编译。帧回调留在平台层。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1444 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | `starter_runtime_set_screen_size` 只在 S3 编译。改为读显示绑定的宽高。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1461 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | 能力位；chip_model 留在平台层 | 整段能力 JSON 按芯片拆开。`chip_model` 另见 1593 行，留在平台层。编解码和旋转改为能力位与 layout_profile。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1514 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera 是否为 NULL | P4 使用编译期 profile。S3 从 1517 行起按摄像头是否可用改 profile。改为判断摄像头指针。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1549 | #if CONFIG_IDF_TARGET_ESP32S3 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_profile_requested_camera = camera_available;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1553 | #if CONFIG_IDF_TARGET_ESP32P4 | 布局 | layout_profile | 日志里的旋转角度按芯片写死。改为读 layout_profile。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1564 | #if CONFIG_IDF_TARGET_ESP32S3 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `static void service_camera_profile_change(int64_t current_ms)`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1593 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | OTA 请求里的 `chip_model` 字符串，P4 为 `ESP32-P4`，其他 ESP 目标为 `ESP32-S3`。留在平台层。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1863 | #if !CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `video = video && s_call_wechat && starter_media_camera_available();`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1868 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_call_camera_enabled = video;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 1924 | #if !CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_call_video = s_call_video && s_call_wechat;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 2102 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_call_camera_enabled = false;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 2480 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `if (s_call_video) configure_remote_video_presentation(data, false);`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 3168 | #if !CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `if (!wechat \\|\\| !starter_media_camera_available()) return false;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 3670 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_call_camera_enabled = false;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 3693 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `if (s_call_video) configure_remote_video_presentation(payload, false);`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 3872 | #if !CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_call_video = s_call_video && starter_media_camera_available();`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 3875 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_call_camera_enabled = s_call_video;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 4690 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `case EVENT_CALL_CAMERA:`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 4760 | #if CONFIG_IDF_TARGET_ESP32S3 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `service_camera_profile_change(current_ms);`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 4824 | #elif CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | P4 分支调用 `starter_recognition_init` 并装入另一组 TiRTC 回调。装载留在平台层。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 4833 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | `.on_video = on_tirtc_video` 只出现在 P4 的回调表。留在平台层。 |
| esp-idf/components/starter_runtime/src/starter_runtime.c | 5070 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `esp_err_t starter_runtime_call_set_camera_enabled(uint32_t session_generation, bool enabled)`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_media_common/include/starter_media.h | 217 | #if CONFIG_IDF_TARGET_ESP32S3 && CONFIG_STARTER_AQUARIUM | 能力 | 能力位 | 水族箱通话语音声明的条件是 S3 且 `CONFIG_STARTER_AQUARIUM`。改为能力位。 |
| esp-idf/components/starter_media_common/include/starter_media.h | 239 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层；旋转数字改由 layout_profile 传入 | 仅 P4 声明 `starter_media_set_remote_video_presentation`。函数留在平台层，角度改由 layout_profile 传入。 |
| esp-idf/components/starter_media_s3/starter_media.c | 1761 | #if CONFIG_IDF_TARGET_ESP32S3 | 能力 | 能力位，同时把 worker 数改入 budget | 下一行设置视频准入，随后 `starter_media_workers_commit(..., 4 : 3)`。准入改为能力位。worker 数改为 budget。本行归类为能力。 |
| esp-idf/components/starter_console/src/starter_console.c | 238 | #if CONFIG_IDF_TARGET_ESP32S3 | 芯片 | 留在平台层 | S3 任务采样名包含 `board_audio_tx` 和 `taskLVGL`。控制台任务表留在平台层。 |
| esp-idf/components/starter_console/src/starter_console.c | 278 | #if CONFIG_IDF_TARGET_ESP32S3 | 芯片 | 留在平台层 | 下一行是 `TaskHandle_t handles[TASK_SAMPLE_COUNT];`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_console/src/starter_console.c | 618 | #if CONFIG_IDF_TARGET_ESP32S3 | 芯片 | 留在平台层 | S3 才编译 `command_audio_control`。调试命令留在平台层。 |
| esp-idf/components/starter_console/src/starter_console.c | 1240 | #if CONFIG_IDF_TARGET_ESP32S3 | 芯片 | 留在平台层 | S3 才注册 `audio-control`。调试命令留在平台层。 |
| esp-idf/components/starter_runtime/src/starter_aquarium.inc | 185 | #if CONFIG_IDF_TARGET_ESP32S3 | 芯片 | 留在平台层 | 水族箱访客动作包在 S3 宏里。本轮按它仍依赖该芯片的脚本运行时，留在平台层。 |
| esp-idf/components/starter_runtime/include/starter_runtime.h | 234 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | 能力位 | 声明 `starter_runtime_call_set_camera_enabled`。与 `starter_runtime.c` 5070 行同一能力。 |
| esp-idf/components/starter_runtime/include/starter_runtime.h | 248 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 声明 `starter_runtime_set_screen_size`。与 `starter_runtime.c` 1444 行同一布局入口。 |
| esp-idf/components/starter_product/src/starter_script_profile.c | 12 | #if !CONFIG_IDF_TARGET_ESP32S3 \|\| CONFIG_FREERTOS_SMP | 芯片 | 留在平台层 | 条件是 `!CONFIG_IDF_TARGET_ESP32S3 \|\| CONFIG_FREERTOS_SMP`，下一行是 `pxCurrentTCBs`。调度器挂钩留在平台层。 |
| esp-idf/components/starter_tirtc/include/starter_tirtc.h | 172 | #if CONFIG_IDF_TARGET_ESP32S3 | 能力 | 能力位 | 声明 `starter_tirtc_set_video_admission`。与 `starter_tirtc.c` 598 行同一能力门闩。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 27 | #if CONFIG_IDF_TARGET_ESP32P4 && CONFIG_STARTER_PIPELINE_DIAGNOSTICS | 芯片 | 留在平台层 | P4 诊断构建才检查 `StaticSemaphore_t` 尺寸。ABI 断言留在平台层。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 38 | #if CONFIG_IDF_TARGET_ESP32S3 | 芯片 | 留在平台层 | S3 断言 `StaticTask_t == 100`。这是 TiRTC ABI。留在平台层。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 41 | #elif CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | P4 断言 `StaticTask_t == 340`。这是 TiRTC ABI。留在平台层。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 131 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `static atomic_uint s_debug_video_submit_state; /* 0=run, 1=pause, 2=wait IDR */`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 139 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `atomic_store(&s_debug_video_submit_state, 0);`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 147 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `if (!starter_tirtc_connected() \\|\\| starter_tirtc_mode() != STARTER_TIRTC_CALL)`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 166 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `return atomic_load(&s_debug_video_submit_state);`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 175 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `return atomic_load(&s_debug_video_submit_skipped);`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 184 | #if CONFIG_STARTER_PIPELINE_DIAGNOSTICS && CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `if (starter_tirtc_mode() != STARTER_TIRTC_CALL) return true;`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 232 | #if CONFIG_IDF_TARGET_ESP32P4 && CONFIG_STARTER_PIPELINE_DIAGNOSTICS | 芯片 | 留在平台层 | 下一行是 `static void sdk_transport_log(const char *format, va_list args)`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 512 | #if !CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `if (mode == STARTER_TIRTC_VOIP) return;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 598 | #if CONFIG_IDF_TARGET_ESP32S3 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `static bool (*s_video_admission)(starter_tirtc_mode_t mode);`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 617 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `\\|\\| mode == STARTER_TIRTC_CALL`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 707 | #if CONFIG_IDF_TARGET_ESP32S3 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `static int s3_on_subscribe_video(tirtc_conn_t connection, uint8_t stream_id)`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 728 | #if CONFIG_IDF_TARGET_ESP32S3 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `.on_subscribe_video = s3_on_subscribe_video,`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 838 | #if CONFIG_IDF_TARGET_ESP32P4 && CONFIG_STARTER_PIPELINE_DIAGNOSTICS | 芯片 | 留在平台层 | 下一行是 `tgtrp_set_log_callback(sdk_transport_log);`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 1122 | #if !CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `&& mode != STARTER_TIRTC_VOIP`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 1173 | #if CONFIG_IDF_TARGET_ESP32S3 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `if (!video_admitted()) return false;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 1180 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `\\|\\| mode == STARTER_TIRTC_CALL`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 1306 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `&& mode != STARTER_TIRTC_VOIP`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_tirtc/src/starter_tirtc.c | 1318 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `if (ret >= 0 && mode == STARTER_TIRTC_VOIP) {`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 22 | #if CONFIG_IDF_TARGET_ESP32P4 | 布局 | layout_profile | 下一行是 `#include "icon_big.h"`。P4 才编入大图标。改为按 layout_profile 选择资源。 |
| esp-idf/components/starter_product/src/starter_product.c | 65 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | P4 包含 `display_driver.h`、`p4_video.h`、`bsp/display.h`；另一支包含 `board_display.h`。头文件选择留在平台层。 |
| esp-idf/components/starter_product/src/starter_product.c | 88 | #if CONFIG_IDF_TARGET_ESP32P4 | 布局 | display 绑定的宽高 | 编译期写成 `LCD_H_RES 480`、`LCD_V_RES 320`。运行期 800×480 在 `product_x`（659 行起）另判。改为显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 274 | #if !CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行保存 `esp_lcd_panel_io_handle_t`。SDK 句柄留在平台层。 |
| esp-idf/components/starter_product/src/starter_product.c | 322 | #if !CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | 精简提示音状态只在非 P4 编译。由显示模式或 budget 决定是否启用。 |
| esp-idf/components/starter_product/src/starter_product.c | 340 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `static int64_t s_call_rotation_hint_hide_ms;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 366 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `static bool s_previous_call_camera_enabled;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 463 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `static lv_obj_t *s_call_camera_button;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 502 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 平台层调用 display.set_backlight | P4 调用 `bsp_display_brightness_set`。BSP 调用留在平台层，产品侧改为 `display.set_backlight` 或 `set_awake`。 |
| esp-idf/components/starter_product/src/starter_product.c | 659 | #if CONFIG_IDF_TARGET_ESP32P4 | 布局 | display 绑定的宽高 | `product_x` 用 `display_driver_width/height` 区分 800×480 与注释里的 480×320。改为绑定宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 781 | #if !CONFIG_IDF_TARGET_ESP32P4 | 布局 | layout_profile | 下一行是 `static const lv_font_t *product_ui_font(void)`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 864 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `static lv_timer_t *s_video_timer;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 950 | #if !CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | 下一行是 `if (s_display_mode != S3_DISPLAY_FULL) return;`。这是资源占用或精简显示路径。改为读 budget，或读由预算决定的显示模式。 |
| esp-idf/components/starter_product/src/starter_product.c | 961 | #if CONFIG_IDF_TARGET_ESP32P4 | 布局 | layout_profile | 下一行是 `product_y(36)`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 1053 | #if !CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | 下一行是 `if (s_display_mode != S3_DISPLAY_FULL) break;`。这是资源占用或精简显示路径。改为读 budget，或读由预算决定的显示模式。 |
| esp-idf/components/starter_product/src/starter_product.c | 1111 | #if !CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | 下一行是 `if (s_display_mode != S3_DISPLAY_FULL) break;`。这是资源占用或精简显示路径。改为读 budget，或读由预算决定的显示模式。 |
| esp-idf/components/starter_product/src/starter_product.c | 1494 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `} else if (action == ACTION_CALL_CAMERA) {`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 1607 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 下一行是 `lv_obj_set_ext_click_area(button, 2);`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 1704 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 下一行是 `lv_obj_set_pos(button, 264, 186);`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 1722 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 下一行是 `lv_obj_set_pos(dot, (lv_coord_t)(11 + i * 10), 21);`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 1746 | #if CONFIG_IDF_TARGET_ESP32P4 | 布局 | layout_profile | 下一行是 `static const lv_img_dsc_t s_wechat_call_icon_big = {`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 1762 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 下一行是 `lv_obj_set_pos(button, 264, 134);`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 1778 | #if CONFIG_IDF_TARGET_ESP32P4 | 布局 | layout_profile | 下一行是 `if (xiaotai_wechat_call_use_big(display_driver_height())) {`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 1799 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 下一行是 `lv_obj_set_pos(button, 2, 0);`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 1880 | #if !CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | 下一行是 `static void play_reduced_feedback_tone(void)`。这是资源占用或精简显示路径。改为读 budget，或读由预算决定的显示模式。 |
| esp-idf/components/starter_product/src/starter_product.c | 1918 | #if !CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | 下一行是 `if (atomic_exchange(&s_reduced_feedback_tone, false) && ring_kind == CALL_RING_NONE) {`。这是资源占用或精简显示路径。改为读 budget，或读由预算决定的显示模式。 |
| esp-idf/components/starter_product/src/starter_product.c | 2071 | #if CONFIG_IDF_TARGET_ESP32P4 | 布局 | layout_profile | 下一行是 `uint16_t zoom = (uint16_t)(256 * display_driver_height() / 240);`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 2266 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 下一行是 `lv_obj_set_size(tap, 248, 160);`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 2351 | #if CONFIG_IDF_TARGET_ESP32P4 | 布局 | layout_profile | 下一行是 `lv_img_set_pivot(canvas, 0, 0);`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 2536 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 下一行是 `const int key_x = 14, key_y = 59, step_x = 98, step_y = 40;`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 2678 | #if !CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `static bool s_contact_video_visible;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 2694 | #if !CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_contact_video_visible = contact_video_available();`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 2720 | #if !CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `if (!s_contact_video_visible) {`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 2758 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_call_camera_button = make_button(screen, "摄像头已开", 116, 184, 88, 42,`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 2806 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `const char *source = product->call_video`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 2829 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `label_set_text_if_changed(s_call_status_label, incoming ? "来电" :`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 2847 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `set_object_visible(s_call_camera_button, active && product->call_video);`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 2869 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `if (product->call_video) {`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 3121 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 下一行是 `const int tabs_y = 40; /* Clear the enlarged back target, including tolerance. */`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 3283 | #if !CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | 下一行是 `if (s_display_mode != S3_DISPLAY_FULL) return;`。这是资源占用或精简显示路径。改为读 budget，或读由预算决定的显示模式。 |
| esp-idf/components/starter_product/src/starter_product.c | 3300 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 直接调用 `p4_video_ui_reset`。视频对象留在平台层。 |
| esp-idf/components/starter_product/src/starter_product.c | 3352 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_call_camera_button = NULL;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 3488 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 下一行是 `static void draw_dot_mouth(uint32_t columns, lv_coord_t x, lv_coord_t y)`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 3780 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 下一行是 `dots = s_page == PAGE_HOME_FACE && s_face_default_ai && !s_face_tag_active;`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 3853 | #if CONFIG_IDF_TARGET_ESP32S3 | 布局 | layout_profile | 下一行是 `draw_dot_mouth(columns, geometry.mouth_x, geometry.mouth_y);`。这是坐标、字号、图标或旋转。改为读 layout_profile 和显示绑定的宽高。 |
| esp-idf/components/starter_product/src/starter_product.c | 3977 | #if !CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | 下一行是 `static lv_obj_t *s_light_labels[4];`。这是资源占用或精简显示路径。改为读 budget，或读由预算决定的显示模式。 |
| esp-idf/components/starter_product/src/starter_product.c | 4102 | #if !CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `if (s_page == PAGE_CONTACT_DETAIL && s_contact_video_visible != contact_video_available())`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 4273 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_call_rotation_hint = 0U;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 4290 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `\\|\\| product.call_camera_enabled != s_previous_call_camera_enabled`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 4297 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_call_rotation_hint = 0U;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 4320 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `if (s_call_rotation_hint_hide_ms != 0 &&`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 4719 | #if CONFIG_IDF_TARGET_ESP32P4 | 能力 | camera / encoded_camera / 能力位 | 下一行是 `s_previous_call_camera_enabled = product.call_camera_enabled;`。这是摄像头、通话视频或页面能力是否存在。改为判断 camera、encoded_camera 或能力位。 |
| esp-idf/components/starter_product/src/starter_product.c | 4742 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `product_video_timer_sync();`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_product/src/starter_product.c | 4768 | #if !CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | 下一行是 `static void (*s_previous_render_monitor)(lv_disp_drv_t *, uint32_t, uint32_t);`。这是资源占用或精简显示路径。改为读 budget，或读由预算决定的显示模式。 |
| esp-idf/components/starter_product/src/starter_product.c | 4928 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `static void product_video_timer_sync(void)`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_product/src/starter_product.c | 4960 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 调用 `display_driver_init`。P4 显示驱动留在平台层，产品只接收 LVGL 绑定。 |
| esp-idf/components/starter_product/src/starter_product.c | 4974 | #if !CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | S3 的 `start_lvgl_port` 使用 `esp_lcd` 句柄。留在平台层。 |
| esp-idf/components/starter_product/src/starter_product.c | 5031 | #if !CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | S3 全帧画布配置在这一支。这是 PSRAM 画布预算。改为读 budget。 |
| esp-idf/components/starter_product/src/starter_product.c | 5069 | #if !CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | 下一行是 `product_render_probe_install(s_display);`。这是资源占用或精简显示路径。改为读 budget，或读由预算决定的显示模式。 |
| esp-idf/components/starter_product/src/starter_product.c | 5078 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `render_page();`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_product/src/starter_product.c | 5087 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `(void)lv_timer_create(product_tick, 100, NULL);`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_product/src/starter_product.c | 5099 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 仅 P4 创建 `call_ring` 任务。尚未证明它属于布局或能力。留在平台层，迁移前核对 S3 铃声路径。 |
| esp-idf/components/starter_product/src/starter_product.c | 5111 | #if !CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `static void unregister_s3_view(void)`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_product/src/starter_product.c | 5219 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `ESP_RETURN_ON_ERROR(display_hardware_init(), TAG, "display hardware");`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_product/src/starter_product.c | 5266 | #if CONFIG_IDF_TARGET_ESP32P4 | 芯片 | 留在平台层 | 下一行是 `ESP_LOGI(TAG, "XiaoTai P4 UI ready: %ux%u touch, audio/video contacts, sleep=%s",`。这是芯片或 SDK 接口差异。留在平台层。 |
| esp-idf/components/starter_product/src/starter_product.c | 5283 | #if CONFIG_IDF_TARGET_ESP32P4 | 资源 | budget | 下一行是 `return s_started;`。这是资源占用或精简显示路径。改为读 budget，或读由预算决定的显示模式。 |

## 立创符号

`szpi_board_` 在 `platforms/` 的 11 行如下。277 行是类型，其余 10 行是调用。迁移时这 11 行都不再出现该前缀。

| 文件 | 行 | 种类 | 替代 | 说明 |
| --- | --- | --- | --- | --- |
| esp-idf/components/starter_product/src/starter_product.c | 277 | 类型 | display | 保存 `szpi_board_display_t`。改为显示绑定。 |
| esp-idf/components/starter_product/src/starter_product.c | 506 | 调用 | display.set_awake | `szpi_board_display_set_awake`。 |
| esp-idf/components/starter_product/src/starter_product.c | 4966 | 调用 | display.bind_lvgl | `szpi_board_display_init`。初始化仍在 board.init 之后。 |
| esp-idf/components/starter_product/src/starter_product.c | 5158 | 调用 | inputs.close | `szpi_board_display_release_touch`。草案把触摸释放并进输入关闭。 |
| esp-idf/components/starter_product/src/starter_product.c | 5177 | 调用 | board.deinit | `szpi_board_display_deinit`。 |
| esp-idf/components/starter_media_s3/starter_media.c | 635 | 调用 | power.set_amplifier | `szpi_board_power_amplifier`。 |
| esp-idf/components/starter_media_s3/starter_media.c | 1625 | 调用 | board.init | `szpi_board_init`。 |
| esp-idf/components/starter_media_s3/starter_media.c | 1626 | 调用 | audio | `szpi_board_audio_adapter`。 |
| esp-idf/components/starter_media_s3/starter_media.c | 1749 | 调用 | camera | `szpi_board_camera_adapter`。 |
| esp-idf/components/starter_media_s3/starter_media.c | 1800 | 调用 | 缺口 | `szpi_board_i2c_bus`。公共头不提供 I2C 句柄，总线留在板内 init。 |
| esp-idf/components/starter_media_s3/starter_media.c | 1811 | 调用 | 缺口 | `szpi_board_select_lcd`。草案没有运行期片选字段。收进 display.init 的板内步骤，或另补一个只给多面板使用的函数。 |

## CoreS3 宏

`boards/m5stack/cores3-lite/` 用 21 条宏把 `szpi_board_*` 改成 `cores3_*`。`platforms/` 里没有 `cores3_` 调用。

| 文件 | 行 | 宏 | 替代 |
| --- | --- | --- | --- |
| boards/m5stack/cores3-lite/board_display.h | 24 | szpi_board_display_init | display.bind_lvgl |
| boards/m5stack/cores3-lite/board_display.h | 25 | szpi_board_display_set_awake | display.set_awake |
| boards/m5stack/cores3-lite/board_display.h | 26 | szpi_board_display_t | xiaotai_board_display_t |
| boards/m5stack/cores3-lite/board_display.h | 27 | szpi_board_display_release_touch | inputs.close |
| boards/m5stack/cores3-lite/board_display.h | 28 | szpi_board_display_deinit | board.deinit |
| boards/m5stack/cores3-lite/board_bus.h | 15 | szpi_board_i2c_bus | 缺口：总线留在板内 |
| boards/m5stack/cores3-lite/board_bus.h | 16 | szpi_board_init | board.init |
| boards/m5stack/cores3-lite/board_bus.h | 17 | szpi_board_power_amplifier | power.set_amplifier |
| boards/m5stack/cores3-lite/board_bus.h | 18 | szpi_board_power_camera | power.set_camera_power |
| boards/m5stack/cores3-lite/board_bus.h | 19 | szpi_board_select_lcd | 缺口：片选留在板内，或另补字段 |
| boards/m5stack/cores3-lite/board_adapter.h | 26 | szpi_board_audio_adapter | audio |
| boards/m5stack/cores3-lite/board_adapter.h | 27 | szpi_board_audio_capture | audio 现有采集 |
| boards/m5stack/cores3-lite/board_adapter.h | 28 | szpi_board_audio_format | audio 现有格式 |
| boards/m5stack/cores3-lite/board_adapter.h | 29 | szpi_board_audio_init | board.init 内的音频准备 |
| boards/m5stack/cores3-lite/board_adapter.h | 30 | szpi_board_audio_play | audio 现有播放 |
| boards/m5stack/cores3-lite/board_adapter.h | 31 | szpi_board_audio_ready | audio 现有就绪 |
| boards/m5stack/cores3-lite/board_adapter.h | 32 | szpi_board_audio_set_muted | audio 现有静音 |
| boards/m5stack/cores3-lite/board_adapter.h | 33 | szpi_board_audio_set_volume | audio 现有音量 |
| boards/m5stack/cores3-lite/board_adapter.h | 34 | szpi_board_camera_adapter | camera |
| boards/m5stack/cores3-lite/board_adapter.h | 35 | szpi_board_camera_init | board.init 内的摄像头准备 |
| boards/m5stack/cores3-lite/board_adapter.h | 36 | szpi_board_camera_stop | camera 现有停止 |

## P4 硬件符号

`starter_product.c` 里 `p4_video_` 有 7 处：67 行是 include，658 行是注释，其余 5 处是调用。`display_driver_` 与 `bsp_display_brightness_set` 另列。这些符号留在平台层，产品只接收绑定、宽高和背光。

| 行 | 符号 | 种类 | 替代 |
| --- | --- | --- | --- |
| 67 | p4_video.h | include | 留在平台层 |
| 658 | p4_video.c | 注释 | 不迁移 |
| 503 | bsp_display_brightness_set | 调用 | display.set_backlight |
| 664 | display_driver_width/height | 调用 | display 绑定宽高 |
| 665 | display_driver_height | 调用 | display 绑定宽高 |
| 667 | display_driver_width | 调用 | display 绑定宽高 |
| 671 | display_driver_height | 调用 | display 绑定宽高 |
| 691 | display_driver_width/height | 调用 | display 绑定宽高 |
| 762 | display_driver_width | 调用 | display 绑定宽高 |
| 1508 | p4_video_rotate_remote_clockwise | 调用 | layout_profile 的旋转；函数留在平台层 |
| 1779 | display_driver_height | 调用 | display 绑定宽高 |
| 2074 | display_driver_height | 调用 | display 绑定宽高 |
| 2353 | display_driver_height | 调用 | display 绑定宽高 |
| 3301 | p4_video_ui_reset | 调用 | 留在平台层 |
| 4932 | p4_video_ui_active | 调用 | 留在平台层 |
| 4941 | p4_video_ui_tick | 调用 | 留在平台层 |
| 4954 | p4_video_ui_tick | 调用 | 留在平台层 |
| 4961 | display_driver_handles_t | 类型 | 留在平台层 |
| 4962 | display_driver_init | 调用 | display.bind_lvgl |
| 5268 | display_driver_width | 调用 | display 绑定宽高 |
| 5269 | display_driver_height | 调用 | display 绑定宽高 |

## BK 符号

`platforms/beken` 的 70 行 `xiaotai_board_` 如下。种类按这一行是调用、定义、类型还是标签来标。缺口行在替代列写“缺口”。

| 文件 | 行 | 种类 | 替代 | 说明 |
| --- | --- | --- | --- | --- |
| platforms/beken/src/xiaotai_headless_ui.c | 26 | 调用 | board.init 之后设置 indicator | 指示灯结构只有 set。初始化并进 board.init。 |
| platforms/beken/src/xiaotai_headless_ui.c | 72 | 调用 | indicator.set | 双色开关，对齐觅感现有参数。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 9 | 标签 | 不迁移 | 日志标签，没有调用。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 53 | 调用 | power.set_amplifier(false) | 关断功放。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 64 | 调用 | power.set_amplifier 的板内步骤 | 公共头不单列 prepare。板内在打开功放前完成。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 88 | 调用 | power.set_amplifier(true) | 开始播放时打开功放。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 101 | 调用 | power.set_amplifier(false) | 停止播放时关闭功放。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 123 | 定义 | audio | 格式函数定义在平台文件。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 126 | 定义 | audio | 返回现有音频格式。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 191 | 调用 | power.set_amplifier | 静音分支走功放空闲。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 192 | 调用 | power.set_amplifier | 按静音状态开关功放。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 195 | 定义 | audio | 适配器定义在 platforms/beken/src/xiaotai_onboard_audio.c，不在 boards/。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 197 | 定义 | audio | 静态适配器表。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 213 | 定义 | audio | 提示音函数定义。沿用现有音频适配器，不新增字段。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 217 | 调用 | power.set_amplifier 的板内步骤 | 提示音开始前的功放准备。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 226 | 调用 | power.set_amplifier(true) | 提示音打开功放。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 227 | 调用 | audio 现有 stop | 平台内部调用自己的停止函数。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 233 | 定义 | audio | 提示音写函数定义。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 241 | 定义 | audio | 提示音请求停止的定义。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 247 | 定义 | audio | 提示音停止函数定义。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 249 | 调用 | power.set_amplifier(false) | 停止提示音时关闭功放。 |
| platforms/beken/src/xiaotai_onboard_audio.c | 255 | 调用 | power.set_amplifier(false) | 提示音结束后关断功放。 |
| platforms/beken/src/xiaotai_key_input.c | 17 | 调用 | inputs.read_pressed | 现有接口报释放电平。草案是按下电平，板内取反。 |
| platforms/beken/src/xiaotai_key_input.c | 37 | 调用 | inputs.open | 按键初始化。 |
| platforms/beken/src/xiaotai_key_input.c | 40 | 调用 | inputs.read_pressed | 日志里的按键采样。 |
| platforms/beken/src/xiaotai_key_input.c | 41 | 调用 | inputs.read_pressed | 日志里的第三键采样。 |
| platforms/beken/src/xiaotai_eyes_ui.c | 40 | 调用 | display.eyes_present | 双眼是否在位。 |
| platforms/beken/src/xiaotai_eyes_ui.c | 56 | 调用 | display，kind 为 EYES | 初始化并进 board.init 之后的显示绑定。 |
| platforms/beken/runtime/src/xiaotai_touch.c | 17 | 类型 | inputs.read_touch | 函数参数类型，没有调用。 |
| platforms/beken/runtime/src/xiaotai_touch.c | 32 | 类型 | inputs.read_touch | 局部变量类型。 |
| platforms/beken/runtime/src/xiaotai_touch.c | 33 | 调用 | inputs.read_touch | 读取触摸点。 |
| platforms/beken/runtime/src/xiaotai_touch.c | 47 | 调用 | inputs.open | 打开触摸。 |
| platforms/beken/runtime/src/xiaotai_touch.c | 57 | 调用 | inputs.close | 关闭触摸。 |
| platforms/beken/runtime/src/xiaotai_button.c | 23 | 调用 | inputs.read_pressed | 释放电平改为按下电平，板内取反。 |
| platforms/beken/runtime/src/xiaotai_button.c | 33 | 调用 | inputs.read_pressed | 同一按键的又一次采样。 |
| platforms/beken/runtime/src/xiaotai_button.c | 90 | 调用 | inputs.open | 按键初始化。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 582 | 调用 | 缺口 | flush 路径的前置检查。不升到 xiaotai_board_t。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 618 | 调用 | 缺口 | BK 帧类型的提交。先做 LVGL 绑定，再从产品路径去掉。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 635 | 调用 | 缺口 | flush 路径的前置检查。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 687 | 调用 | 缺口 | 直接提交帧。不升到 xiaotai_board_t。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 828 | 调用 | 缺口 | flush 路径的前置检查。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 887 | 调用 | 缺口 | 直接提交帧。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 898 | 调用 | display.bind_lvgl | 今天直接初始化面板。产品改为接收绑定。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 906 | 调用 | probe | 面板探测。必选失败应让 init 失败。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 940 | 调用 | 缺口 | 局部刷新前的检查。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 957 | 调用 | 缺口 | 直接提交帧。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 970 | 调用 | 缺口 | 帧代数不升到 xiaotai_board_t。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 976 | 调用 | 缺口 | 局部提交留在平台内部。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 987 | 调用 | 缺口 | flush 路径的前置检查。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 1018 | 调用 | 缺口 | 直接提交帧。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 1026 | 调用 | 缺口 | flush 路径的前置检查。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 1043 | 调用 | 缺口 | 直接提交帧。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 1445 | 调用 | display.set_backlight | 背光开关。 |
| platforms/beken/runtime/src/xiaotai_ui.c | 1450 | 调用 | display.set_backlight(true) | 打开背光。 |
| platforms/beken/runtime/src/xiaotai_touch_policy.c | 7 | 类型 | inputs.read_touch | 策略函数的参数类型。 |
| platforms/beken/runtime/src/xiaotai_audio.c | 55 | 类型 | audio | 保存现有适配器指针。 |
| platforms/beken/runtime/src/xiaotai_audio.c | 215 | 调用 | audio 现有 write | 提示音写入。 |
| platforms/beken/runtime/src/xiaotai_audio.c | 228 | 调用 | audio 现有 start | 提示音开始。 |
| platforms/beken/runtime/src/xiaotai_audio.c | 247 | 调用 | audio 现有 stop | 提示音停止。 |
| platforms/beken/runtime/src/xiaotai_audio.c | 283 | 调用 | audio 现有 request_stop | 请求停止提示音。 |
| platforms/beken/runtime/src/xiaotai_audio.c | 1283 | 调用 | audio | 取得现有适配器。 |
| platforms/beken/runtime/src/xiaotai_audio.c | 1291 | 类型 | audio | 局部格式变量。 |
| platforms/beken/runtime/src/xiaotai_audio.c | 1307 | 调用 | audio 现有 is_valid | 沿用现有格式校验。 |
| platforms/beken/runtime/src/xiaotai_audio.c | 1800 | 调用 | audio | 再次取得适配器。 |
| platforms/beken/runtime/src/xiaotai_audio.c | 1819 | 调用 | audio | 再次取得适配器。 |
| platforms/beken/runtime/include/xiaotai_touch_policy.h | 24 | 类型 | inputs.read_touch | 头文件里的参数声明。 |
| platforms/beken/runtime/src/xiaotai_video.c | 71 | 调用 | encoded_camera，回调留在平台层 | reserve 带 BK 回调类型。公共头只收 start/stop/request_keyframe。reserve 收进 start 前的板内步骤。 |
| platforms/beken/runtime/src/xiaotai_video.c | 203 | 调用 | encoded_camera.start | 开始编码流。 |
| platforms/beken/runtime/src/xiaotai_video.c | 236 | 调用 | encoded_camera.request_keyframe | 请求关键帧。 |
| platforms/beken/runtime/src/xiaotai_video.c | 252 | 调用 | encoded_camera.stop | 停止编码流。 |

## 五块板的清单事实

| 板 | 清单 id | migration.stage | 交互 | 布局 | board_model | 硬件证据 |
| --- | --- | --- | --- | --- | --- | --- |
| 立创 S3 | `lckfb-esp32s3` | platform-project | touch-full | compact | 与 id 相同，CMake 第 3 行 | 证据仍在固件工程的 hardware-ir.json |
| CoreS3 | `m5stack-cores3-lite` | board-adapter | touch-full | compact | `m5stack-esp32s3-cores3-lite`，CMake 第 3 行 | `boards/m5stack/cores3-lite/hardware-ir.json` |
| P4 | `waveshare-esp32p4-touch-lcd-43c-v10` | platform-project | touch-full | large | `waveshare-p4-4.3`，CMake 第 3 行 | 证据仍在固件工程的 hardware-ir.json |
| 立创 BK | `lckfb-bk7258` | platform-project | touch-full | compact | 与 id 相同，`ap/CMakeLists.txt` 第 4 行 | 清单没有 hardware_ir，证据是固件工程的 probe-report |
| 觅感 | `mgkfb-bk7258` | board-adapter | eyes-key | compact | 与 id 相同，`ap/CMakeLists.txt` 第 4 行 | `docs/boards/mgkfb-bk7258/hardware-ir.json` |

`board.json` 的 `id` 与 `XIAOTAI_BOARD_MODEL` 在 CoreS3 和 P4 上不是同一字符串。`xiaotai_board_t.id` 用清单 id。

## P4 main 未列入源文件列表的目录

`platforms/esp-idf/waveshare_p4/component_sources.cmake` 第 15–18 行列出的 `main/` 源文件只有 `display_driver.c`、`camera_pipeline.c`、`media_governor.c`。下表是同一次 `179ac7f` 上、不在该列表中的 `.c` 物理行。等级是未用构建输出复核。

| 目录 | 文件数 | 行数 |
| --- | --- | --- |
| `application` | 12 | 8528 |
| `connectivity` | 2 | 2635 |
| `protocols` | 9 | 12957 |
| `services` | 26 | 23164 |
| `debug` | 2 | 1156 |
| 合计（不含 `ui/`） | 51 | 48440 |
| `ui/` | 11 | 267629 |

在 `compile_commands.json` 出现之前，不删除这些目录。
