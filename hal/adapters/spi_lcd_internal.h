// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/drivers/display_spi_lcd.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/spi.h"

typedef xiaotai_err_t (*xiaotai_spi_lcd_init_t)(const xiaotai_spi_panel_ops_t *, xiaotai_spi_panel_t *);
xiaotai_err_t xiaotai_display_spi_lcd_create(const xiaotai_display_spi_lcd_config_t *config, const char *name,
                                            uint32_t profile, xiaotai_spi_lcd_init_t init,
                                            const xiaotai_display_t **out);
void xiaotai_display_spi_lcd_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx);
