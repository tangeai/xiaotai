// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"

// Private, task only. Zero initialize once. Borrow the bus and exclusive
// device access until close. Allow oscillator startup before open. Each
// physical START to STOP must take less than 0.95 s (ETM25E-01 section 8.6).
typedef struct {
    atomic_bool busy;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
} rx8025t_t;

typedef struct {
    unsigned year, month, day; // 2000..2099, 1..12, 1..31
    unsigned weekday;          // 0 Sunday .. 6 Saturday, supplied by caller
    unsigned hour, minute, second;
} rx8025t_time_t;

enum { RX8025T_VDET = 1, RX8025T_VLF = 2 };

typedef struct {
    const char *model;
    int (*open)(rx8025t_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, uint32_t transfer_ms);
} rx8025t_driver_t;

// Calendar only: takes over timer, alarms and FOUT. Retry open on failure.
extern const rx8025t_driver_t rx8025t_driver;
// VDET: compensation interrupted; VLF: data lost, read returns INVALID_STATE.
int rx8025t_flags(rx8025t_t *, uint8_t *flags, uint32_t transfer_ms);
int rx8025t_read(rx8025t_t *, rx8025t_time_t *, uint32_t transfer_ms);
// Set from a trusted source, acknowledging previously observed faults only
// after the calendar transfer succeeds. On failure retry the entire write.
int rx8025t_write(rx8025t_t *, const rx8025t_time_t *, uint32_t transfer_ms);
int rx8025t_close(rx8025t_t *);
