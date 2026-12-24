// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <driver/lcd_types.h>
#include <stdint.h>

bk_err_t bk_lcd_spi_partial_display(uint8_t id, const lcd_display_area_t *area, uint8_t *pixels);
bk_err_t bk_lcd_spi_frame_display(uint8_t id, uint8_t *pixels, uint32_t size);
bk_err_t bk_lcd_spi_wait_display_complete(uint8_t id);
