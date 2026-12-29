// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

/* Private control plane. One stationary zeroed instance per device. Serialize
 * calls in task context, holding the borrowed bus and 64fs BCLK through close.
 * Keep the amplifier disabled during setup/teardown; open leaves DAC muted.
 * After a bus failure retry close until it succeeds before releasing the bus. */
typedef struct {
    uint32_t address, rate_hz, bclk_hz;
    int gain_db;
} es8389_config_t;

typedef struct {
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *i2c;
    uint32_t address;
    bool fault;
} es8389_t;

typedef struct {
    const char *model;
    int (*open)(es8389_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const es8389_config_t *);
} es8389_driver_t;
extern const es8389_driver_t es8389_driver;
int es8389_dac_mute(es8389_t *, bool mute);
int es8389_volume(es8389_t *, int half_db); /* -191..64 */
int es8389_close(es8389_t *);
