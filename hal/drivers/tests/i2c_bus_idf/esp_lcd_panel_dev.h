// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "driver/gpio.h"

typedef void *esp_lcd_panel_handle_t;

enum {
    LCD_RGB_ELEMENT_ORDER_RGB = 0,
    LCD_RGB_ELEMENT_ORDER_BGR = 1,
};

typedef struct {
    int reset_gpio_num;
    int rgb_ele_order;
    uint32_t bits_per_pixel;
    void *vendor_config;
} esp_lcd_panel_dev_config_t;
