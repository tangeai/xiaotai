// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

/* Private registration seam. One zero-initialized stationary instance per chip.
 * Task context. Exclusively lend the endpoint (<=400 kHz) and optional output
 * GPIO (physical or virtual, initially inactive). Keep supplies and synchronous
 * MCLK, BCLK and LRCK stable through close. Start from power-on defaults.
 * Open muted. After any I/O failure call close until success before reusing
 * resources. Failed open before identification owns nothing. Close idempotent.
 * BUSY means retry outside callbacks. No handle is allocated or destroyed.
 */
enum { ES8311_PHILIPS = 1, ES8311_DAC = 1, ES8311_BOTH = 3 };
typedef struct {
    uint32_t address, rate_hz, external_mclk_hz, bits, format, mode;
    uint32_t settle_ms, pa_enable_ms;
    xiaotai_gpio_t *pa;
    bool active_low;
} es8311_config_t;
typedef struct {
    atomic_bool busy;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *i2c;
    const xiaotai_gpio_ops_t *gpio;
    es8311_config_t cfg;
    bool fault, playing;
} es8311_t;
typedef struct {
    const char *model;
    int (*open)(es8311_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const es8311_config_t *,
                uint32_t ms);
} es8311_driver_t;
extern const es8311_driver_t es8311_driver;
int es8311_close(es8311_t *, uint32_t ms);
int es8311_dac_mute(es8311_t *, bool mute, uint32_t ms);
int es8311_adc_mute(es8311_t *, bool mute, uint32_t ms);
int es8311_volume(es8311_t *, int half_db, uint32_t ms); // -191..64
int es8311_gain(es8311_t *, int db, uint32_t ms);        // ADC scale 0..42, step 6
