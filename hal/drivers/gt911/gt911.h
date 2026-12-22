// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

// Private task-only polling driver. Assembly supplies stable power and a
// completed reset/address strap with INT floating. No GPIO ownership.
typedef struct {
    uint32_t address; // 7-bit, fixed for this instance
    uint32_t width, height; // native output before mirrors, then swap
    bool mirror_x, mirror_y, swap_xy;
} gt911_config_t;

typedef struct {
    atomic_bool busy;
    gt911_config_t cfg;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *i2c;
    uint32_t span_x, span_y;
} gt911_t;
typedef struct {
    const char *model;
    int (*open)(gt911_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const gt911_config_t *, uint32_t);
} gt911_driver_t;
extern const gt911_driver_t gt911_driver;

enum { GT911_MAX_POINTS = 5 };
typedef struct {
    uint32_t x, y, id, size;
} gt911_point_t;
typedef struct {
    bool ready; // false: no update; true with count zero: all released
    uint32_t count;
    gt911_point_t points[GT911_MAX_POINTS];
} gt911_frame_t;

// Zero-init once, keep stationary. One reader per device address. Keep bus
// alive until close. Retry BUSY outside callbacks. Errors leave output
// unchanged; re-poll status after bus errors (ACK may have taken effect).
int gt911_read(gt911_t *, gt911_frame_t *, uint32_t ms);
int gt911_close(gt911_t *, uint32_t ms);
