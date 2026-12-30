// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"

// Private, task-only. One zero-initialized instance per device. Borrow the
// bus and exclusive register access until close. Board owns power and reset.
// Open takes over both banks in GPIO mode; not for live LED or IRQ users.
// On init failure restore attempted writes best effort; reset before reuse
// if recovery is uncertain. Close leaves pins unchanged. Timeout per transfer.
typedef struct {
    atomic_bool busy;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    uint32_t address;
} aw9523_t;

typedef struct {
    uint32_t address;
    uint32_t outputs, levels; // P0 low byte, P1 high; levels must be a subset of outputs
    bool push_pull_p0;
} aw9523_config_t;

typedef struct {
    const char *model;
    int (*open)(aw9523_t *, xiaotai_chip_query_t, xiaotai_i2c_t *,
                const aw9523_config_t *, uint32_t transfer_ms);
} aw9523_driver_t;

extern const aw9523_driver_t aw9523_driver;
// One bank per call. Reads sample pins (clears pending interrupt on bank).
int aw9523_read(aw9523_t *, uint32_t bank, uint8_t *pins, uint32_t transfer_ms);
// Masked input pins update only the output latch; direction is unchanged.
int aw9523_write(aw9523_t *, uint32_t bank, uint32_t mask, uint32_t levels, uint32_t transfer_ms);
int aw9523_close(aw9523_t *);
