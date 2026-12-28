// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/display_st7796.h"

#include "spi_lcd_internal.h"

xiaotai_err_t xiaotai_display_st7796_create(const xiaotai_display_st7796_config_t *config,
                                            const xiaotai_display_t **out)
{
    return xiaotai_display_spi_lcd_create(config, "st7796", XIAOTAI_SPI_PANEL_ST7796, NULL, out);
}

void xiaotai_display_st7796_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx)
{
    xiaotai_display_spi_lcd_report(display, write, ctx);
}
