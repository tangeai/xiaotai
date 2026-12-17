// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/display_st7789.h on the SPI LCD part, with
 * ESP-IDF's own ST7789 controller driver (esp_lcd). */
#include "xiaotai/drivers/display_st7789.h"

#include "display_spi_lcd_esp.h"
#include "esp_lcd_panel_st7789.h"

xiaotai_err_t xiaotai_display_st7789_create(const xiaotai_display_st7789_config_t *config,
                                            const xiaotai_display_t **out)
{
    return xiaotai_display_spi_lcd_create(config, "st7789", esp_lcd_new_panel_st7789, out);
}

void xiaotai_display_st7789_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx)
{
    xiaotai_display_spi_lcd_report(display, write, ctx);
}
