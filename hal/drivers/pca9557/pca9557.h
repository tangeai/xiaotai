// SPDX-License-Identifier: MIT
#pragma once
/* Private model registration and test seam. Task context only.
 * One zero-initialized, stationary instance per device. Caller exclusively
 * lends a configured <=400 kHz bus endpoint until close, keeps storage alive
 * through all calls, and handles power, active-low RESET and recovery delay.
 * Reopen after external reset. Close leaves pins unchanged. Concurrent or
 * recursive operations may return BUSY; retry outside bus callbacks.
 * P0 high releases the open drain and requires an external pull-up.
 */
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/i2c.h"

typedef struct {
    atomic_bool busy;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *i2c;
    const xiaotai_gpio_ops_t *gpio;
    xiaotai_gpio_provider_t provider;
    xiaotai_gpio_binding_t *binding;
    uint32_t address;
} pca9557_t;

typedef struct {
    uint32_t address, outputs, levels, invert;
} pca9557_config_t;

typedef struct {
    const char *model;
    int (*open)(pca9557_t *, xiaotai_chip_query_t, xiaotai_i2c_t *,
                const pca9557_config_t *, uint32_t ms);
} pca9557_driver_t;

extern const pca9557_driver_t pca9557_driver;
enum pca9557_register { PCA_PINS, PCA_LATCH, PCA_INVERT, PCA_INPUTS };
// Pins reflect input register (including polarity); latch reports programmed bits.
int pca9557_read(pca9557_t *, enum pca9557_register, uint32_t mask, uint32_t *bits, uint32_t ms);
int pca9557_write(pca9557_t *, uint32_t mask, uint32_t levels, uint32_t ms);
int pca9557_invert(pca9557_t *, uint32_t mask, uint32_t invert, uint32_t ms);
int pca9557_direction(pca9557_t *, uint32_t mask, uint32_t outputs, uint32_t levels, uint32_t ms);
int pca9557_bind(pca9557_t *, uint32_t first);
int pca9557_unbind(pca9557_t *, uint32_t ms);
int pca9557_close(pca9557_t *);
