// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

/* Private LIN1 ADC + DAC to MonoOut control plane, not the class D speaker.
 * Serialize in task context on one zeroed instance. Borrow the bus and supply
 * 256fs MCLK through close; slave also requires 64fs BCLK and external LRCK.
 * Keep external PA off during transitions. Open starts muted at -96 dB.
 * Wake restores volume and mute. In CLOSE_ONLY retry close before reuse. */
typedef enum { ES8374_SLAVE, ES8374_MASTER } es8374_role_t;
typedef enum { ES8374_I2S, ES8374_LEFT_JUSTIFIED } es8374_format_t;
typedef enum { ES8374_CLOSED, ES8374_ACTIVE, ES8374_STANDBY, ES8374_CLOSE_ONLY } es8374_state_t;

typedef struct {
    uint32_t address, rate_hz, mclk_hz, bits;
    es8374_role_t role;
    es8374_format_t format;
} es8374_config_t;

typedef struct {
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *i2c;
    es8374_config_t config;
    es8374_state_t state;
    uint8_t attenuation;
    bool muted;
} es8374_t;

typedef struct {
    const char *model;
    int (*open)(es8374_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const es8374_config_t *);
} es8374_driver_t;

extern const es8374_driver_t es8374_driver;
int es8374_volume(es8374_t *, int percent); /* 0..100, independent of mute */
int es8374_dac_mute(es8374_t *, bool mute);
int es8374_standby(es8374_t *);
int es8374_wake(es8374_t *);
int es8374_close(es8374_t *);
