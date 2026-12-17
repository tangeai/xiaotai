// SPDX-License-Identifier: MIT
#pragma once
/* ESP-IDF, inside hal/drivers only: the SPI LCD part (display_spi_lcd.c) with
 * the controller's esp_lcd panel constructor, for the controller drivers. */
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_panel_io.h"
#include "xiaotai/drivers/display_spi_lcd.h"

typedef esp_err_t (*xiaotai_spi_lcd_new_panel_t)(const esp_lcd_panel_io_handle_t io,
                                                 const esp_lcd_panel_dev_config_t *config,
                                                 esp_lcd_panel_handle_t *panel);

/* name: the controller as the report shows it ("st7796"); a literal. */
xiaotai_err_t xiaotai_display_spi_lcd_create(const xiaotai_display_spi_lcd_config_t *config, const char *name,
                                             xiaotai_spi_lcd_new_panel_t new_panel, const xiaotai_display_t **out);
void xiaotai_display_spi_lcd_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx);
