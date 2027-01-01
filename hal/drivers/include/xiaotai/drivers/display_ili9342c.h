// SPDX-License-Identifier: MIT
#pragma once
/* ILI9342C colour LCD on a 4-wire SPI bus (display_spi_lcd.h: optional FT5x06
 * touch, PWM backlight or the board's own switch). The panel is
 * 320x240 in its native frame. */
#include "xiaotai/drivers/display_spi_lcd.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_display;

typedef xiaotai_display_spi_lcd_config_t xiaotai_display_ili9342c_config_t;

/* [board] Creates the part without touching the hardware; open() powers it.
 * Returns XIAOTAI_ERR_INVALID_ARG if native_width != 320 or
 * native_height != 240 (before swap_xy), or for two backlight controls.
 * Failure leaves *out unchanged. The configuration is copied; *out lives
 * for the whole run. The board owns the optional touch bus and switch context. */
xiaotai_err_t xiaotai_display_ili9342c_create(const xiaotai_display_ili9342c_config_t *config,
                                              const struct xiaotai_display **out);
/* [any] Diagnostics: open state, bus speed, touch controller identity. */
void xiaotai_display_ili9342c_report(const struct xiaotai_display *display,
                                     void (*write)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif
