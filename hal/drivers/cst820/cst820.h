// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

// Private task API. Zero-init, serialize all calls, lend an already open
// bus through close. Assembly supplies stable power. Every open (including
// reopen) and wake calls reset before identification, including settling.
// Without a callback the caller must complete reset and settling beforehand.
typedef struct {
    uint32_t address, width, height;
    bool auto_sleep; // true only for external interrupt-gated reads, not polling
    int (*reset)(void *ctx, uint32_t ms);
    void *ctx;
} cst820_config_t;

enum cst820_state { CST820_CLOSED, CST820_ACTIVE, CST820_SLEEP, CST820_RECOVERY };
typedef struct {
    enum cst820_state state;
    cst820_config_t cfg;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *i2c;
} cst820_t;

typedef struct {
    const char *model;
    int (*open)(cst820_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const cst820_config_t *, uint32_t);
} cst820_driver_t;
extern const cst820_driver_t cst820_driver;

enum cst820_event { CST820_DOWN, CST820_UP, CST820_CONTACT };
typedef struct {
    enum cst820_event event;
    uint32_t x, y;
} cst820_point_t;

// ms is per bus transaction/reset. Errors preserve output. A transport
// error requires wake (reset, identify, reconfigure) or close and reopen.
// Close only detaches; it neither wakes the chip nor releases the bus.
int cst820_read(cst820_t *, cst820_point_t *, uint32_t ms);
// After read returns XIAOTAI_ERR_INVALID_RESPONSE, true means bus NACK
// (RECOVERY); false means malformed report (ACTIVE, next read allowed).
bool cst820_needs_recovery(const cst820_t *);
int cst820_sleep(cst820_t *, uint32_t ms);
int cst820_wake(cst820_t *, uint32_t ms);
int cst820_close(cst820_t *);
