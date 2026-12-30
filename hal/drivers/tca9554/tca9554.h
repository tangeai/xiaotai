// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"

// Task only. Zero initialize; borrow the bus and own register access exclusively
// until close. Timeout per transfer. Close leaves all pins unchanged.
// Failed open restores attempted writes best effort; check hardware before reuse.
typedef struct {
    atomic_bool busy;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    uint32_t address;
    uint8_t output;
    bool output_valid;
} tca9554_t;

typedef struct {
    uint32_t address;
    uint8_t inputs, levels, polarity; // 1 = input, latch high, inverted input
} tca9554_config_t;

typedef struct {
    const char *model;
    int (*open)(tca9554_t *, xiaotai_chip_query_t, xiaotai_i2c_t *,
                const tca9554_config_t *, uint32_t transfer_ms);
} tca9554_driver_t;

extern const tca9554_driver_t tca9554_driver;

typedef enum {
    TCA9554_INPUT, TCA9554_OUTPUT, TCA9554_POLARITY, TCA9554_CONFIG
} tca9554_reg_t;

// INPUT samples pins and clears interrupt; OUTPUT reads the latch.
// Preload OUTPUT before enabling outputs. INPUT is read only.
int tca9554_read(tca9554_t *, tca9554_reg_t, uint8_t *value, uint32_t ms);
int tca9554_write(tca9554_t *, tca9554_reg_t, uint8_t value, uint32_t ms);
int tca9554_write_pin(tca9554_t *, uint32_t pin, bool high, uint32_t ms);
int tca9554_close(tca9554_t *);
