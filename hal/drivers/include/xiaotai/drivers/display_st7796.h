// SPDX-License-Identifier: MIT
#pragma once
/* ST7796 colour LCD on a 4-wire SPI bus, with an optional FT5x06-class touch
 * controller on an I2C bus and a PWM backlight, as one xiaotai_display_t
 * (xiaotai/hal.h). The panel is turned by its own registers (swap_xy and the
 * mirrors), so the display reports rotation 0 and touch points in the same
 * frame as present(). RGB565 goes out high byte first: the renderer swaps
 * (XIAOTAI_DISPLAY_SWAP_BYTES). */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/hal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* Panel */
    int spi_host;                      /* the platform's SPI host index */
    int sclk_pin, mosi_pin, cs_pin, dc_pin;
    int reset_pin;                     /* -1: none; active low */
    uint32_t hz;
    uint16_t native_width, native_height;
    bool bgr, invert, swap_xy, mirror_x, mirror_y;
    uint32_t transfer_pixels;          /* largest area sent at once; bigger ones are split by rows */
    /* Backlight: PWM, duty = percent */
    int backlight_pin;                 /* -1: none */
    bool backlight_active_low;
    uint32_t backlight_hz;
    int backlight_timer, backlight_channel;
    /* Touch (FT5x06 register map); touch_bus NULL: no touch */
    xiaotai_i2c_bus_t *touch_bus;
    uint8_t touch_address;             /* 0: 0x38 */
    int touch_reset_pin;               /* -1: none; active low */
    /* The controller's frame to the panel's native frame (native_width x
     * native_height), mirrors first; then swap_xy above turns it like the
     * panel. */
    bool touch_mirror_x, touch_mirror_y, touch_swap_xy;
} xiaotai_display_st7796_config_t;

/* [board] Creates the part without touching the hardware; open() powers it.
 * The configuration is copied. *out lives for the whole run. */
xiaotai_err_t xiaotai_display_st7796_create(const xiaotai_display_st7796_config_t *config,
                                            const xiaotai_display_t **out);
/* [any] Diagnostics: open state, bus speed, touch controller identity. */
void xiaotai_display_st7796_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx);

#ifdef __cplusplus
}
#endif
