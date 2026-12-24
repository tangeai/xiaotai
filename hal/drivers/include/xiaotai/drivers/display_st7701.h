// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include "xiaotai/port/dsi.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_display;

/* ST7701 RGB565. The board binds DSI timing and scan buffers to endpoint.
 * Native dimensions precede clockwise rotation. Touch is a separate device. */
typedef struct {
    xiaotai_chip_query_t query;
    uint32_t endpoint;
    uint16_t native_width, native_height;
    uint16_t rotation;           /* 0, 90, 180 or 270 degrees */
    int reset_pin;               /* active low, -1 if disconnected */
    int backlight_pin;           /* -1 if disconnected */
    uint32_t backlight_hz;
    bool backlight_active_low;
} xiaotai_display_st7701_config_t;

/* [board] Copy config without hardware I/O. query lives for the whole run.
 * INVALID_ARG for invalid configuration, NOT_SUPPORTED for missing capabilities.
 * On success *out lives for the whole run. open() powers and initializes it. */
xiaotai_err_t xiaotai_display_st7701_create(const xiaotai_display_st7701_config_t *config,
                                           const struct xiaotai_display **out);

#ifdef __cplusplus
}
#endif
