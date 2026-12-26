// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/board_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Optional getters used by generated tables for system-managed devices.
 * ctx points to a static xiaotai_chip_query_t. The HAL binds only the
 * selected v1 endpoints. Absent or incompatible parts return NULL. */
const xiaotai_audio_input_t *xiaotai_managed_mic(void *ctx, size_t index);
const xiaotai_audio_output_t *xiaotai_managed_speaker(void *ctx, size_t index);
const xiaotai_camera_t *xiaotai_managed_camera(void *ctx, size_t index);
const xiaotai_display_t *xiaotai_managed_display(void *ctx, size_t index);
const xiaotai_touch_t *xiaotai_managed_touch(void *ctx, size_t index);

#ifdef __cplusplus
}
#endif
