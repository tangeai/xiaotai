// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/i2c.h"
#include <stdbool.h>

// Private, zero-initialized instance. Caller serializes access, supplies power,
// clock and a minimum-delay callback, and lends the bus until close succeeds.
// Timeout is per transfer. Gain ceiling is a raw 10-bit value (0x10 = unity).
typedef struct {
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    enum { OV5647_CLOSED, OV5647_STANDBY, OV5647_STREAMING, OV5647_CLOSE_ONLY } state;
} ov5647_t;

typedef struct {
    const char *model;
    int (*open)(ov5647_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, void (*delay_ms)(uint32_t),
                uint32_t gain_ceiling, uint32_t timeout_ms);
} ov5647_driver_t;

extern const ov5647_driver_t ov5647_driver;
// Only controls MODE_SELECT. Does not program the capture format or receiver.
int ov5647_stream(ov5647_t *, bool enable, uint32_t timeout_ms);
// Safe even after failed open. Retry if standby could not be confirmed.
int ov5647_close(ov5647_t *, uint32_t timeout_ms);
