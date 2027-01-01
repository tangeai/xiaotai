// SPDX-License-Identifier: MIT
#pragma once
/* ST7789 colour LCD on a 4-wire SPI bus (display_spi_lcd.h: optional FT5x06
 * touch, PWM backlight) through ESP-IDF's own ST7789 controller driver (esp_lcd). */
#include "xiaotai/drivers/display_spi_lcd.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_display;

typedef xiaotai_display_spi_lcd_config_t xiaotai_display_st7789_config_t;

/* [board] Creates the part without touching the hardware; open() powers it.
 * The configuration is copied. *out lives for the whole run. */
xiaotai_err_t xiaotai_display_st7789_create(const xiaotai_display_st7789_config_t *config,
                                            const struct xiaotai_display **out);
/* [any] Diagnostics: open state, bus speed, touch controller identity. */
void xiaotai_display_st7789_report(const struct xiaotai_display *display,
                                   void (*write)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif
