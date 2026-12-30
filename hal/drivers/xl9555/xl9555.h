// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"

/* Private model interface. Task context, one stationary zeroed instance per
 * chip. Lend an already opened bus (<=400 kHz), with exclusive access to
 * this address until successful close. No external resets while active.
 * Open and close temporarily or permanently release ALL pins to input.
 * Any transfer failure (including during open) requires close; retry failed
 * close before reuse. Two ports are NOT electrically atomic. */
typedef struct {
    uint32_t address, outputs, levels, invert;
} xl9555_config_t;

typedef struct {
    atomic_bool busy;
    enum { XL9555_CLOSED, XL9555_ACTIVE, XL9555_CLOSE_ONLY } state;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *i2c;
    uint32_t address;
    struct xl9555_shadow { uint32_t outputs, levels, invert; } committed;
} xl9555_t;

typedef struct {
    const char *model;
    int (*open)(xl9555_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const xl9555_config_t *);
} xl9555_driver_t;

extern const xl9555_driver_t xl9555_driver, pca9555_driver;

/* P0 occupies bits 0..7. Set bits in outputs select output; levels
 * programs the latch before enabling drive. Masked values are in place.
 * Read pins includes hardware polarity; read latch returns programmed bits. */
/* XL9555_CONFIG reads native direction bits: 1 = input, 0 = output. */
enum xl9555_register { XL9555_PINS, XL9555_LATCH, XL9555_POLARITY, XL9555_CONFIG };
int xl9555_read(xl9555_t *, enum xl9555_register, uint32_t *bits);
int xl9555_write(xl9555_t *, uint32_t mask, uint32_t levels);
int xl9555_write_pin(xl9555_t *, uint32_t pin, uint32_t level);
int xl9555_invert(xl9555_t *, uint32_t mask, uint32_t invert);
/* Same address only. Direction/configure attempt to restore the previous
 * settings on failure, but still require close even if restoration succeeds. */
int xl9555_configure(xl9555_t *, const xl9555_config_t *);
int xl9555_direction(xl9555_t *, uint32_t mask, uint32_t outputs, uint32_t levels);
int xl9555_close(xl9555_t *);
