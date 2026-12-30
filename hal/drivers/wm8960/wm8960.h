// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

/* Private, task context only. Use one stationary, zero-initialized instance
 * per device. Keep the borrowed bus and synchronous clocks until close succeeds.
 * I2S slave, stereo L/RINPUT1 (MICBIAS on), AC-coupled headphone outputs.
 * Open starts muted at unity gain. Standby retains gain and mute for wake.
 * On any transfer error only close is allowed; retry until successful. */
typedef enum {
    WM8960_HEADPHONES = 1, WM8960_SPEAKERS = 2, WM8960_BOTH = 3
} wm8960_output_t;

typedef struct {
    uint32_t address, mclk_hz, rate_hz, bits;
    wm8960_output_t output;
} wm8960_config_t;

typedef enum {
    WM8960_CLOSED, WM8960_ACTIVE, WM8960_STANDBY, WM8960_CLOSE_ONLY
} wm8960_state_t;

typedef struct {
    atomic_bool busy;
    wm8960_state_t state;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    wm8960_output_t output;
    bool muted;
    uint16_t shadow[56]; /* Last acknowledged words, including update strobes. */
} wm8960_t;

typedef struct {
    const char *model;
    int (*open)(wm8960_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const wm8960_config_t *);
} wm8960_driver_t;

extern const wm8960_driver_t wm8960_driver;
int wm8960_volume(wm8960_t *, int percent); /* 0 = digital silence, 100 = 0 dB */
int wm8960_mute(wm8960_t *, bool mute);
int wm8960_standby(wm8960_t *);
int wm8960_wake(wm8960_t *);
int wm8960_close(wm8960_t *);
