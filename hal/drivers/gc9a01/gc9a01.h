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
 * (setup/hold >=30 ns). Start with stable rails and inhibited backlight.
 * RESX required for deterministic recovery; lend it initially high.
 * ms covers the operation, including waits. Untimed SPI open/close and PWM
 * set are checked on return. CS hold and fault cleanup (up to 10 ms per
 * safety output) may extend beyond timeout. */
typedef struct {
    uint32_t controller, cs, spi_hz; // zero Hz selects the 10 MHz ceiling
    xiaotai_gpio_t *external_cs, *dc, *reset, *light;
    xiaotai_pwm_t *pwm;
    uint32_t hz, brightness_ppm; // PWM only
    bool active_low, invert, bgr, mirror_x, mirror_y;
    uint32_t rotation; // degrees: 0, 90, 180 or 270; mirrors in panel axes
    uint32_t width, height; // before MV, within 240 x 240
    uint32_t col, row;      // calibrated origin in rotated address space
} gc9a01_config_t;
typedef struct {
    atomic_bool busy;
    xiaotai_spi_t *bus;
    const xiaotai_spi_ops_t *spi;
    const xiaotai_gpio_ops_t *gpio;
    const xiaotai_pwm_ops_t *pwm;
    gc9a01_config_t cfg;
    uint32_t chunk;
    bool swap_xy, selected, visible, awake, fault, frame_ready;
} gc9a01_t;
typedef struct {
    const char *model;
    int (*open)(gc9a01_t *, xiaotai_chip_query_t, const gc9a01_config_t *, uint32_t ms);
} gc9a01_driver_t;
extern const gc9a01_driver_t gc9a01_driver;

/* Each open leaves the backlight off. Explicitly confirm a successful full
 * clear or first frame AFTER completion. Serialize external refresh and
 * drain its callbacks before close. Sleep preserves an existing confirmation
 * only with GRAM retained. After I/O failure or timeout retry close before
 * reopening. BUSY means retry outside callbacks. If light control is absent
 * or fails, assembly must gate visibility independently. */
int gc9a01_frame_ready(gc9a01_t *, uint32_t ms);
/* Display blanking keeps GRAM accessible. Wake always enables display. */
int gc9a01_display(gc9a01_t *, bool on, uint32_t ms);
int gc9a01_power(gc9a01_t *, bool awake, uint32_t ms);
int gc9a01_close(gc9a01_t *, uint32_t ms);
/* One synchronous diagnostic window, exactly w*h pixels, high byte first.
 * Clip before calling. Continuous scanout belongs to the port. */
int gc9a01_write(gc9a01_t *, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                   const uint8_t *be565, size_t bytes, uint32_t ms);
