// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/spi.h"
#include <stdbool.h>
#include <stddef.h>

/* Private task-only control driver. Supply stable power, completed hardware
 * reset and exclusive D/C. Assembly gates visibility until a full clear.
 * Native CS, four-wire mode 0, MSB first. Confirm module address straps,
 * power and gamma profile before use. */
typedef struct {
    uint32_t controller, cs, spi_hz; // zero Hz selects 10 MHz
    xiaotai_gpio_t *dc;
    uint32_t width, height; // native portrait dimensions
    uint32_t rotation;      // degrees: 0, 90, 180, 270
    uint32_t col, row;      // calibrated origin AFTER rotation
    bool bgr, invert;
} st7735_config_t;

typedef enum {
    ST7735_CLOSED, ST7735_ACTIVE, ST7735_SLEEP, ST7735_CLOSE_ONLY
} st7735_state_t;

typedef struct {
    atomic_bool busy;
    st7735_state_t state;
    st7735_config_t cfg;
    const xiaotai_spi_ops_t *spi;
    const xiaotai_gpio_ops_t *gpio;
    xiaotai_spi_t *bus;
    uint32_t chunk;
} st7735_t;

/* Stationary zero-initialized instance. ms covers waits and rollback;
 * untimed SPI open/close checked on return. After any I/O error call close
 * until successful before reclaiming pins. Never reuse a failed-close
 * SPI handle for transfers. */
typedef struct {
    const char *model;
    int (*open)(st7735_t *, xiaotai_chip_query_t, const st7735_config_t *, uint32_t ms);
} st7735_driver_t;
extern const st7735_driver_t st7735_driver, st7735s_driver;

int st7735_close(st7735_t *, uint32_t ms);
int st7735_power(st7735_t *, bool awake, uint32_t ms);
int st7735_invert(st7735_t *, bool invert, uint32_t ms);
/* One synchronous diagnostic block, exactly w*h big-endian RGB565 pixels.
 * Continuous refresh belongs to the port. */
int st7735_write(st7735_t *, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                 const uint8_t *pixels, size_t bytes, uint32_t ms);
