// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* [glue] Export the media pipeline's nonblocking borrowed live video frame
 * source into *out by value before xiaotai_framework_start(), without exposing
 * media or decoder handles. Targets without downlink video decoding may return
 * XIAOTAI_ERR_NOT_SUPPORTED (leaving *out untouched) or provide a source whose
 * acquire() returns false when no video is active. Returns
 * XIAOTAI_ERR_INVALID_ARG on NULL out; errors leave *out untouched. */
xiaotai_err_t xiaotai_media_live_video_source_get(xiaotai_live_video_source_t *out);

/* Optional media provider. [glue] Bind both callbacks by value or two
 * NULLs for a display without video. [renderer] Invoke through the
 * installed copy callback. */
xiaotai_err_t xiaotai_media_live_video_copy(
    uint64_t generation, const xiaotai_ui_surface_buffer_t *dst,
    uint8_t quarter_turns, bool cover, uint64_t *sequence, bool *visible);

#ifdef __cplusplus
}
#endif
