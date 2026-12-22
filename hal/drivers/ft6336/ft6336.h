// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

// Private task API. Zero-init once, keep stationary. Exclusively lend pins
// and retain bus and instance through successful close (even after failed
// open). Retry BUSY outside callbacks. Supply stable; without RST, assembly
// must finish startup first. INT assumes active-low report pulses.
typedef struct {
    xiaotai_gpio_t *reset, *irq;
    uint32_t address;
    // Raw rectangle, then endpoint scale, mirror in native axes, then swap.
    uint32_t left, top, span_x, span_y, width, height;
    bool mirror_x, mirror_y, swap_xy;
} ft6336_config_t;

typedef struct {
    atomic_bool busy, pending;
    ft6336_config_t cfg;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *i2c;
    const xiaotai_gpio_ops_t *gpio;
    bool ready, subscribed, held;
    int64_t low_since;
} ft6336_t;
typedef struct {
    const char *model;
    int (*open)(ft6336_t *, xiaotai_chip_query_t, xiaotai_i2c_t *, const ft6336_config_t *, uint32_t);
} ft6336_driver_t;
extern const ft6336_driver_t ft6336_driver;

enum ft6336_event { FT6336_DOWN, FT6336_UP, FT6336_CONTACT };
typedef struct {
    uint32_t x, y, id;
    enum ft6336_event event;
} ft6336_point_t;
typedef struct {
    uint32_t count, active;
    ft6336_point_t points[2];
} ft6336_frame_t;
// Read anytime while open. Pending is a coalesced hint for the task, seeded
// on subscription. On error leave output unchanged. Count includes explicit
// UP records; active excludes them. Empty snapshot releases all contacts.
bool ft6336_pending(const ft6336_t *);
int ft6336_read(ft6336_t *, ft6336_frame_t *, uint32_t ms);
int ft6336_close(ft6336_t *, uint32_t ms);
