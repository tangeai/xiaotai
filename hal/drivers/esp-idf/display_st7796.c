// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/display_st7796.h on the SPI LCD part, with
 * Espressif's ST7796 controller driver (espressif/esp_lcd_st7796). */
#include "xiaotai/drivers/display_st7796.h"

#include "display_spi_lcd_esp.h"
#include "esp_lcd_st7796.h"

xiaotai_err_t xiaotai_display_st7796_create(const xiaotai_display_st7796_config_t *config,
                                            const xiaotai_display_t **out)
{
    return xiaotai_display_spi_lcd_create(config, "st7796", esp_lcd_new_panel_st7796, NULL, out);
}

void xiaotai_display_st7796_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx)
{
    xiaotai_display_spi_lcd_report(display, write, ctx);
}
