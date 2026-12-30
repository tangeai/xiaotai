// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

// Private, single task owner. Zero initialize. Assembly supplies power, clock,
// reset and mode programming. Borrow the bus exclusively for this sensor
// through successful close. Timeout is per transfer (open uses at most three).
typedef struct {
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    enum { SC2336_CLOSED, SC2336_STANDBY, SC2336_RUNNING, SC2336_RECOVER } state;
} sc2336_t;

typedef struct {
    const char *model;
    xiaotai_err_t (*open)(sc2336_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, uint32_t);
} sc2336_driver_t;
extern const sc2336_driver_t sc2336_driver;

// A failed write may have reached the sensor. Only close may retry standby
// after such an error, including a failed open.
xiaotai_err_t sc2336_set_stream(sc2336_t *dev, bool enable, uint32_t transfer_ms);
xiaotai_err_t sc2336_close(sc2336_t *dev, uint32_t transfer_ms);
