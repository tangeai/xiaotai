// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/spi.h"
#include <stdbool.h>
#include <stddef.h>

/* Private, task only. One stationary zero-initialized instance. Assembly
 * lends distinct outputs through successful close, supplies stable power,
 * hardware reset (if reset omitted), and gates light until a full frame.
 * Native active-low CS only; port must meet panel setup/hold timing.
 * ms covers the whole operation; untimed open/close checked on return.
 * On error call close before reuse. CLOSE_ONLY permits only release retry. */
typedef struct {
    uint32_t controller, cs, spi_hz; // zero Hz selects 10 MHz
    xiaotai_gpio_t *dc, *reset;
    uint32_t width, height, rotation; // logical size, 0/90/180/270 degrees
    bool bgr, invert, mirror_x, mirror_y; // toggle MX/MY after rotation
} st7796_config_t;

typedef enum {
    ST7796_CLOSED, ST7796_ACTIVE, ST7796_SLEEP, ST7796_FAULT, ST7796_CLOSE_ONLY
} st7796_state_t;
typedef struct {
    atomic_bool busy;
    st7796_state_t state;
    xiaotai_spi_t *bus;
    const xiaotai_spi_ops_t *spi;
    const xiaotai_gpio_ops_t *gpio;
    st7796_config_t cfg;
    uint32_t chunk;
} st7796_t;
typedef struct {
    const char *model;
    int (*open)(st7796_t *, xiaotai_chip_query_t, const st7796_config_t *, uint32_t ms);
} st7796_driver_t;
extern const st7796_driver_t st7796_driver;
int st7796_power(st7796_t *, bool awake, uint32_t ms);
int st7796_invert(st7796_t *, bool invert, uint32_t ms);
int st7796_close(st7796_t *, uint32_t ms);
/* Synchronous diagnostic window, exactly w*h RGB565 pixels, high byte
 * first. Continuous display refresh belongs to the port. */
int st7796_write(st7796_t *, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                 const uint8_t *be565, size_t bytes, uint32_t ms);
