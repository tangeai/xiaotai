// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai/port/spi.h"
#include <stdbool.h>
#include <stddef.h>

/* Private, task only. One stationary zero-initialized instance. Driver owns
 * the SPI endpoint (mode 0, MSB first). Lend distinct outputs until close
 * succeeds, even on failed open. For XIAOTAI_SPI_CS_EXTERNAL lend a dedicated
 * active-low select initially high. Native CS timing is a port requirement
 * (setup/hold >=40 ns). Start with stable rails and inhibited backlight.
 * Without RESX, assembly must complete power-on hardware reset first.
 * ms covers the operation, including waits. Untimed SPI open/close and PWM
 * set are checked on return. CS hold and fault cleanup (up to 10 ms per
 * safety output) may extend beyond timeout. */
typedef struct {
    uint32_t controller, cs, spi_hz; // zero Hz selects the 10 MHz ceiling
    xiaotai_gpio_t *external_cs, *dc, *reset, *light;
    xiaotai_pwm_t *pwm;
    uint32_t hz, brightness_ppm; // PWM only
    bool active_low, invert, bgr;
    uint32_t width, height; // logical dimensions after rotation
    uint32_t rotation;      // clockwise degrees: 0, 90, 180, 270
} ili9341_config_t;
typedef struct {
    atomic_bool busy;
    xiaotai_spi_t *bus;
    const xiaotai_spi_ops_t *spi;
    const xiaotai_gpio_ops_t *gpio;
    const xiaotai_pwm_ops_t *pwm;
    ili9341_config_t cfg;
    uint32_t chunk;
    enum { ILI9341_CLOSED, ILI9341_ACTIVE, ILI9341_SLEEP, ILI9341_CLOSE_ONLY } state;
    bool selected, frame_ready;
} ili9341_t;
typedef struct {
    const char *model;
    int (*open)(ili9341_t *, xiaotai_chip_query_t, const ili9341_config_t *, uint32_t ms);
} ili9341_driver_t;
extern const ili9341_driver_t ili9341_driver;

/* Each open leaves the backlight off. Explicitly confirm a successful full
 * clear or first frame AFTER completion. Serialize external refresh and
 * drain its callbacks before close. Sleep preserves an existing confirmation
 * only with GRAM retained. After I/O failure or timeout retry close before
 * reopening. BUSY means retry outside callbacks. If light control is absent
 * or fails, assembly must gate visibility independently. */
int ili9341_frame_ready(ili9341_t *, uint32_t ms);
int ili9341_power(ili9341_t *, bool awake, uint32_t ms);
int ili9341_invert(ili9341_t *, bool invert, uint32_t ms);
int ili9341_close(ili9341_t *, uint32_t ms);
/* One synchronous diagnostic window, exactly w*h pixels, high byte first.
 * Clip before calling. Continuous scanout belongs to the port. */
int ili9341_write(ili9341_t *, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                   const uint8_t *be565, size_t bytes, uint32_t ms);
