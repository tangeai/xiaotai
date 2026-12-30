// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

/* Private stereo control plane. Serialize in task context, one stationary,
 * zeroed object per device. Borrow the endpoint and synchronous clocks
 * (64fs BCLK, 256fs MCLK or 768fs at 16 kHz) through successful close.
 * Keep the PA off during transitions. Open and wake leave playback muted;
 * wake restores the last volume. After I/O failure only retry close. */
enum { ES8388_PHILIPS = 1, ES8388_LEFT_JUSTIFIED = 2 };
typedef struct {
    uint32_t address, rate_hz, mclk_hz, bits, format;
} es8388_config_t;

typedef enum {
    ES8388_CLOSED, ES8388_ACTIVE, ES8388_STANDBY, ES8388_CLOSE_ONLY
} es8388_state_t;

typedef struct {
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *i2c;
    es8388_config_t cfg;
    es8388_state_t state;
    uint8_t attenuation;
} es8388_t;

typedef struct {
    const char *model;
    int (*open)(es8388_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const es8388_config_t *);
} es8388_driver_t;

extern const es8388_driver_t es8388_driver;
int es8388_dac_mute(es8388_t *, bool mute);
int es8388_volume(es8388_t *, int percent); /* -96..0 dB, independent of mute */
int es8388_standby(es8388_t *);
int es8388_wake(es8388_t *);
int es8388_close(es8388_t *);
