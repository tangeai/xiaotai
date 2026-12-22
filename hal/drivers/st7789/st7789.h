// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai/port/spi.h"
#include <stdbool.h>
#include <stddef.h>

/* Private seam, task only. One stationary zero-initialized instance per panel.
 * Exclusively lend distinct outputs and a four-wire MSB-first SPI endpoint
 * until close succeeds, including after open I/O errors. Assembly owns CS:
 * native or XIAOTAI_SPI_CS_EXTERNAL held selected. Start with stable supplies,
 * reset released and light inhibited (preset active-low PWM high before power).
 * BUSY: retry outside callbacks. Fault: retry close. Restore lost external
 * byte framing by hardware reset or CS release before recovery. */
typedef struct {
    xiaotai_gpio_t *dc, *reset, *light;
    xiaotai_pwm_t *pwm;
    uint32_t hz, brightness_ppm; // PWM only
    bool active_low, invert, bgr, swap_xy, mirror_x, mirror_y;
    uint32_t width, height; // visible area before MV, within 240 x 320
    uint32_t col, row;      // module-specific origin after MV/MX/MY
} st7789_config_t;
typedef struct {
    atomic_bool busy;
    xiaotai_spi_t *bus;
    const xiaotai_spi_ops_t *spi;
    const xiaotai_gpio_ops_t *gpio;
    const xiaotai_pwm_ops_t *pwm;
    st7789_config_t cfg;
    uint32_t chunk;
    bool awake, fault, frame_ready;
} st7789_t;
typedef struct {
    const char *model;
    int (*open)(st7789_t *, xiaotai_chip_query_t, xiaotai_spi_t *, const st7789_config_t *, uint32_t ms);
} st7789_driver_t;
extern const st7789_driver_t st7789_driver;
/* Open leaves the controller awake but the backlight off. After EACH open,
 * the caller must explicitly confirm a completed full visible clear or frame.
 * For external refresh, wait for actual successful completion, not submission.
 * Serialize refresh with control operations and drain stale completions before
 * close/reopen. A partial write never qualifies. Sleep retains confirmation
 * only while panel power and GRAM are retained. Without a controllable light,
 * assembly must gate visibility externally. GPIO/PWM failure also requires
 * external isolation if darkness is safety critical. */
int st7789_frame_ready(st7789_t *, uint32_t ms);
int st7789_power(st7789_t *, bool awake, uint32_t ms);
int st7789_close(st7789_t *, uint32_t ms);
/* Synchronous diagnostic window + block. Clip first. Exactly w*h RGB565
 * pixels, high byte first independent of MADCTL.BGR. No outstanding window.
 * Continuous refresh belongs to the port display channel. */
int st7789_write(st7789_t *, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *be565,
                 size_t bytes, uint32_t ms);
