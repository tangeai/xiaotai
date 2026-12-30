// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include "xiaotai/port/i2c.h"

// Task only, serialized by the owner. Zero initialize once. Supply stable
// power and 20 MHz XCLK; keep ops and the borrowed bus valid until close.
// On open failure call close too: a failed rollback may need another try.
typedef struct {
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    enum { GC0308_CLOSED, GC0308_ACTIVE, GC0308_IDLE, GC0308_CLOSE_ONLY } state;
} gc0308_t;

typedef struct {
    const char *model;
    int (*open)(gc0308_t *, const xiaotai_i2c_ops_t *, xiaotai_i2c_t *,
                void (*delay_ms)(uint32_t));
} gc0308_driver_t;

extern const gc0308_driver_t gc0308_driver;
// A failed transition leaves hardware state uncertain: close before reuse.
int gc0308_standby(gc0308_t *, bool idle);
int gc0308_close(gc0308_t *);
