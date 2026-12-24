// SPDX-License-Identifier: MIT
#pragma once
/* Pure C11 L6 cross-chip ST7701 MIPI-DSI control-plane driver.
 * Task context only; one stationary zero-initialized instance per panel.
 * Depends exclusively on L7 unified bus/OS contracts (dsi, gpio, pwm, atomic).
 * Zero vendor SDK or RTOS headers, zero heap allocations. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/atomic.h"
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/pwm.h"

typedef struct {
    uint32_t endpoint;
    uint16_t native_width;
    uint16_t native_height;
    uint16_t rotation;          /* 0, 90, 180 or 270 degrees clockwise */
    int reset_pin;              /* active low, -1 if disconnected */
    int backlight_pin;          /* -1 if disconnected */
    uint32_t backlight_hz;      /* 0: GPIO on/off; >0: PWM frequency in Hz */
    bool backlight_active_low;
} st7701_config_t;

typedef struct {
    atomic_bool busy;
    st7701_config_t cfg;
    const xiaotai_dsi_ops_t *dsi_ops;
    const xiaotai_gpio_ops_t *gpio_ops;
    const xiaotai_pwm_ops_t *pwm_ops;
    xiaotai_dsi_t *dsi;
    xiaotai_gpio_t *reset_gpio;
    xiaotai_gpio_t *bl_gpio;
    xiaotai_pwm_t *bl_pwm;
    uint8_t brightness_percent;
    bool awake;
    bool fault;
    bool frame_ready;
} st7701_t;

typedef struct {
    const char *model;
    xiaotai_err_t (*open)(st7701_t *, xiaotai_chip_query_t, const st7701_config_t *, uint32_t timeout_ms);
} st7701_driver_t;

extern const st7701_driver_t st7701_driver;

/* Logical dimensions after clockwise rotation (90/270 swaps native width/height). */
xiaotai_err_t st7701_logical_size(const st7701_t *d, uint16_t *width, uint16_t *height);

/* Anti-white-screen gate: open() always leaves backlight OFF. Call after the
 * first valid frame/clear is scanned out to enable backlight at initial_percent. */
xiaotai_err_t st7701_frame_ready(st7701_t *d, uint8_t initial_percent, uint32_t timeout_ms);

/* Backlight brightness 0..100%. 0 turns backlight off; >0 restores backlight. */
xiaotai_err_t st7701_set_backlight_percent(st7701_t *d, uint8_t percent, uint32_t timeout_ms);

/* Panel sleep/wake: sleep disables backlight then sends DISPOFF + SLPIN (>=120 ms);
 * wake sends SLPOUT (>=120 ms) + DISPON and restores backlight only if frame_ready. */
xiaotai_err_t st7701_power(st7701_t *d, bool awake, uint32_t timeout_ms);

/* Shut down panel and release all owned DSI/GPIO/PWM handles. Retryable on fault. */
xiaotai_err_t st7701_close(st7701_t *d, uint32_t timeout_ms);
