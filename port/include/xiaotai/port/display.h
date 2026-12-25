// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_DISPLAY_API_VERSION_MAJOR 1U
#define XIAOTAI_DISPLAY_API_VERSION_MINOR 2U
#define XIAOTAI_DISPLAY_API_VERSION_PATCH 0U

/* Select one advertised mode bit per stream. From 1.1 a display endpoint
 * may accept XIAOTAI_FORMAT_XRGB8888. Unsupported formats fail at open. */
#define XIAOTAI_DISPLAY_FULL 1U
#define XIAOTAI_DISPLAY_REGION 2U

typedef xiaotai_stream_ops_t xiaotai_display_ops_t;

/* Optional 1.2 feature, never an open mode. Check minor, feature,
 * full ops_size and callback first. Control only this open display.
 * Percent outside 0..100 is INVALID_ARG. */
#define XIAOTAI_DISPLAY_BACKLIGHT 4U

typedef struct {
    xiaotai_display_ops_t stream;
    xiaotai_err_t (*set_backlight)(xiaotai_stream_t *, uint32_t percent);
} xiaotai_display_control_ops_t;

#ifdef __cplusplus
}
#endif
