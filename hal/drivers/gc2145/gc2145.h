// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

// Private, single task owner. Zero initialize. Supply stable power, hardware
// reset release and 20 MHz XCLK. Borrow the bus and reserve this sensor until
// close succeeds. Timeout is per transfer. Standby gates output, not power.
typedef struct {
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    enum { GC2145_CLOSED, GC2145_STANDBY, GC2145_RUNNING, GC2145_RECOVER } state;
} gc2145_t;

typedef struct {
    const char *model;
    xiaotai_err_t (*open)(gc2145_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, uint32_t);
} gc2145_driver_t;
extern const gc2145_driver_t gc2145_driver;

// Open configures VGA RGB565 BE with output off. After a failed open or
// stream change, close (retry on failure) before reinitializing.
xiaotai_err_t gc2145_set_stream(gc2145_t *dev, bool enable, uint32_t transfer_ms);
xiaotai_err_t gc2145_close(gc2145_t *dev, uint32_t transfer_ms);
