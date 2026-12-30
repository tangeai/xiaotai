// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"

/* Private model driver. One stationary, zero-initialized instance per chip.
 * Task only. Reserve all command addresses exclusively, wait for power-on
 * reset before open and reopen after external reset. Provide safe external
 * bias while IO is tri-stated during configuration and OC is open drain.
 * Borrow an already open bus-level xiaotai_i2c_t *bus (not open_device).
 * Reserve 7-bit 0x23, 0x24, 0x26 and 0x38..0x3B exclusively until close.
 * ms applies to each transfer, including rollback. Close only detaches;
 * the caller owns the bus. Pin levels and sleep are left unchanged.
 * After failed open, check hardware before reuse. */
enum { CH422G_IO_OE = 1, CH422G_A_SCAN = 4, CH422G_OD_EN = 16 };
enum ch422g_state { CH422G_CLOSED, CH422G_ACTIVE, CH422G_SLEEP, CH422G_CLOSE_ONLY };
enum ch422g_bank { CH422G_IO, CH422G_OC };

typedef struct {
    /* A_SCAN requires IO_OE and repeats io in all four scan slots.
     * OC high releases the pin with OD_EN; otherwise actively drives high. */
    uint32_t mode, io, oc;
} ch422g_config_t;

typedef struct {
    atomic_bool busy;
    enum ch422g_state state;
    const xiaotai_i2c_ops_t *ops;
    xiaotai_i2c_t *bus;
    ch422g_config_t shadow;
} ch422g_t;

typedef struct {
    const char *model;
    int (*open)(ch422g_t *, xiaotai_chip_query_t, xiaotai_i2c_t *bus,
                const ch422g_config_t *, uint32_t ms);
} ch422g_driver_t;

extern const ch422g_driver_t ch422g_driver;
int ch422g_configure(ch422g_t *, const ch422g_config_t *, uint32_t ms);
/* GPIO operations require ACTIVE and scan off. Only IO has physical readback. */
int ch422g_read(ch422g_t *, uint32_t *pins, uint32_t ms);
int ch422g_write(ch422g_t *, enum ch422g_bank, uint32_t mask, uint32_t levels, uint32_t ms);
int ch422g_write_pin(ch422g_t *, enum ch422g_bank, uint32_t pin, uint32_t level, uint32_t ms);
/* SLEEP records the request, not physical status: input changes can wake it.
 * Call wake before further GPIO access even after external wakeup. */
int ch422g_sleep(ch422g_t *, uint32_t ms);
int ch422g_wake(ch422g_t *, uint32_t ms);
int ch422g_close(ch422g_t *);
