// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

// Private registration seam. Task context, one stationary zeroed instance per
// endpoint. Borrow an exclusive address on a <=400 kHz bus. Keep 3.3 V rails
// and synchronous clocks stable until close succeeds. BUSY includes reentry.
// Open muted. After failed open always close before releasing resources.
// Standby retains ownership. Close then reopen to restart.
enum { ES7210_I2S = 1, ES7210_TDM_I2S = 2 };
typedef struct {
    uint32_t address, rate_hz, mclk_hz, sclk_hz, bits, format;
    uint32_t mask; // physical MIC1..4, including any external reference
    int gain_half_db[4];
} es7210_config_t;

typedef struct {
    atomic_bool busy;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    uint32_t address;
    es7210_config_t cfg;
    uint8_t version;
    bool active, muted;
} es7210_t;

typedef struct {
    const char *model;
    int (*open)(es7210_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const es7210_config_t *, uint32_t ms);
} es7210_driver_t;
extern const es7210_driver_t es7210_driver;
int es7210_gain(es7210_t *, const int half_db[4], uint32_t ms);
int es7210_mute(es7210_t *, bool mute, uint32_t ms);
int es7210_standby(es7210_t *, uint32_t ms);
int es7210_close(es7210_t *, uint32_t ms);
