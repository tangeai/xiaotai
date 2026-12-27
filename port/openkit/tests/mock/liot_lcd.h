// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

enum { LIOT_LCD_NO_BACKLIGHT, LIOT_LCD_INTERFACE_I2C, BLACK = 0, WHITE = 1 };
typedef void *liot_lcd_handle_t;
typedef struct { struct { int (*init)(liot_lcd_handle_t); } func; } liot_hal_lcdDev_t;
typedef struct {
    struct {
        int type;
        struct { int num, scl, sda, speed, addr; void *cb; } i2c;
        struct { int type, pin; } blk;
        struct { int pin, delay; } rst;
    } interface;
    liot_hal_lcdDev_t *lcdDev;
} liot_lcd_config_t;

#define LIOT_ADD_DISPLAY(device) extern liot_hal_lcdDev_t device
liot_lcd_handle_t liot_lcd_init(liot_lcd_config_t *);
int liot_lcd_send_cmd(liot_lcd_handle_t, int, void *, int);
void liot_lcd_draw_point(liot_lcd_handle_t, uint32_t, uint32_t, int);
void liot_lcd_clear_screen(liot_lcd_handle_t, int);
void liot_lcd_refresh(liot_lcd_handle_t);
