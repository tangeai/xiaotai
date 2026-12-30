// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"

/* Private model registration. Task context, one stationary zeroed instance
 * per panel. Caller handles power/reset timing and lends a <=400 kHz bus
 * with exclusive access to this address until successful close (also call
 * close after failed open). Internal DC-DC modules only. Timeout per transfer.
 * Concurrent/reentrant calls return BUSY. Retry failed close before reuse. */
typedef enum {
    SH1106_CLOSED, SH1106_ACTIVE, SH1106_SLEEP, SH1106_CLOSE_ONLY
} sh1106_state_t;

typedef struct {
    atomic_bool busy;
    sh1106_state_t state;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    uint32_t address, col, payload;
} sh1106_t;

typedef struct {
    uint32_t address, col; /* First RAM column, 0..4 inclusive. */
    uint8_t contrast;
    bool mirror_x, mirror_y, invert;
} sh1106_config_t;

#define SH1106_CONFIG_DEFAULT { .address = 0x3c, .col = 2, .contrast = 0x80 }

typedef struct {
    const char *model;
    int (*open)(sh1106_t *, xiaotai_chip_query_t, xiaotai_i2c_t *,
                const sh1106_config_t *, uint32_t ms);
} sh1106_driver_t;

extern const sh1106_driver_t sh1106_driver;

/* Active only. Consecutive 128-byte pages, bit 0 first row. A failed
 * write may leave partial RAM contents; resend the entire affected range. */
int sh1106_pages(sh1106_t *, uint32_t first, const uint8_t *, size_t bytes, uint32_t ms);
/* Command errors fence use until close. Only power and close work asleep. */
int sh1106_contrast(sh1106_t *, uint8_t value, uint32_t ms);
int sh1106_invert(sh1106_t *, bool invert, uint32_t ms);
int sh1106_power(sh1106_t *, bool on, uint32_t ms);
int sh1106_close(sh1106_t *, uint32_t ms);
