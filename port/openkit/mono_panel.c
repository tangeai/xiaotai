/*
 * SPDX-FileCopyrightText: 2023 Lierda Science & Technology Group Co., Ltd.
 * SPDX-FileCopyrightText: 2026 Shenzhen Tange Intelligent Technology Co., Ltd. <https://tange.ai>
 * SPDX-License-Identifier: Apache-2.0
 */

/* Integrated OpenKit framebuffer. Keep the board's original power, probe
 * and panel initialization order. No menus, glyphs or key handling here. */
#include "openkit_mono.h"
#include <stddef.h>
#include <stdint.h>

#include "liot_gpio2.h"
#include "liot_i2c.h"
#include "liot_lcd.h"
#include "liot_log.h"
#include "liot_os.h"
#include "liot_sleep.h"

LIOT_ADD_DISPLAY(liot_ssd1306_12864_dev);

#define OLED_DRIVER_VERSION       "SSD1306_SERVICE_V1_20260825"
#define SSD1306_I2C_NUM           1
#define SSD1306_I2C_ADDR_0        0x3C
#define SSD1306_I2C_ADDR_1        0x3D
#define SSD1306_I2C_SDA_PIN       57
#define SSD1306_I2C_SDA_FUNC      3
#define SSD1306_I2C_SCL_PIN       66
#define SSD1306_I2C_SCL_FUNC      2

static liot_lcd_handle_t s_oled;
static bool s_oled_ready;

static void oled_prepare_bus(void)
{
    Liot_SetPinFunc(SSD1306_I2C_SCL_PIN, SSD1306_I2C_SCL_FUNC);
    Liot_SetPinFunc(SSD1306_I2C_SDA_PIN, SSD1306_I2C_SDA_FUNC);
}

int openkit_mono_open(void)
{
    int ret;
    int ret_3c;
    int ret_3d;
    uint8_t probe_cmd = 0xAE;
    liot_hal_lcdDev_t *lcd_dev = &liot_ssd1306_12864_dev;
    LiotSleepModeCfg_t sleep_cfg = {LIOT_SLEEP_MODE_NORMAL};
    liot_lcd_config_t cfg = {
        .interface = {
            .type = LIOT_LCD_INTERFACE_I2C,
            .i2c = {
                .num = SSD1306_I2C_NUM,
                .scl = SSD1306_I2C_SCL_PIN,
                .sda = SSD1306_I2C_SDA_PIN,
                .speed = LIOT_STANDARD_MODE,
                .addr = SSD1306_I2C_ADDR_0,
                .cb = NULL,
            },
            .blk.type = LIOT_LCD_NO_BACKLIGHT,
            .blk.pin = -1,
            .rst.pin = -1,
            .rst.delay = 0,
        },
        .lcdDev = lcd_dev,
    };

    s_oled_ready = false;

    liot_trace("[OLED] driver=%s\r\n", OLED_DRIVER_VERSION);

    Liot_AonPowerCtl(true);
    Liot_SetVoltage(L_DOMAIN_ALL, L_VOLT_3_30V);
    Liot_GpioInit(L_GPIO_25, L_IO_OUTPUT, L_IO_HIGH, NULL);
    Liot_SleepSetMode(&sleep_cfg);
    liot_rtos_task_sleep_ms(300);

    oled_prepare_bus();
    ret = liot_I2cInit(SSD1306_I2C_NUM, LIOT_STANDARD_MODE);
    liot_trace("[OLED] I2C init ret=%d\r\n", ret);
    if (ret != LIOT_I2C_SUCCESS)
    {
        return -1;
    }

    ret_3c = liot_I2cWrite(SSD1306_I2C_NUM, SSD1306_I2C_ADDR_0,
                           0x00, &probe_cmd, 1);
    ret_3d = liot_I2cWrite(SSD1306_I2C_NUM, SSD1306_I2C_ADDR_1,
                           0x00, &probe_cmd, 1);
    liot_I2cRelease(SSD1306_I2C_NUM);
    liot_trace("[OLED] probe 0x3C=%d 0x3D=%d\r\n", ret_3c, ret_3d);

    if (ret_3c == LIOT_I2C_SUCCESS)
    {
        cfg.interface.i2c.addr = SSD1306_I2C_ADDR_0;
    }
    else if (ret_3d == LIOT_I2C_SUCCESS)
    {
        cfg.interface.i2c.addr = SSD1306_I2C_ADDR_1;
    }
    else
    {
        liot_trace("[OLED] no device at 0x3C/0x3D\r\n");
        return -2;
    }

    oled_prepare_bus();
    s_oled = liot_lcd_init(&cfg);
    if (s_oled == NULL)
    {
        liot_trace("[OLED] liot_lcd_init failed\r\n");
        return -3;
    }

    /* liot_lcd_init() creates the framebuffer/transport handle.  This board
     * has no separate OLED reset pin, and the verified NT26F6D0 module needs
     * one deterministic controller init after the address probe. */
    oled_prepare_bus();
    if (lcd_dev->func.init == NULL)
    {
        liot_trace("[OLED] SSD1306 driver has no init callback\r\n");
        return -4;
    }
    ret = lcd_dev->func.init(s_oled);
    liot_trace("[OLED] SSD1306 reinit ret=%d addr=0x%02X\r\n",
               ret, cfg.interface.i2c.addr);
    if (ret != 0)
    {
        return -5;
    }

    /* Keep the original controller sequence.
     * On this I2C LCD backend liot_lcd_send_cmd() can return 1 even though
     * the command was accepted by the SSD1306.  In particular, treating the
     * 0xA5 result as fatal leaves the panel in "entire display ON" mode and
     * produces a permanent white screen.  Always restore RAM display mode
     * with 0xA4 before rendering the first frame.
     */
    ret = liot_lcd_send_cmd(s_oled, 0xA5, NULL, 0);
    liot_trace("[OLED] display-test command ret=%d\r\n", ret);
    liot_rtos_task_sleep_ms(300);
    oled_prepare_bus();
    ret = liot_lcd_send_cmd(s_oled, 0xA4, NULL, 0);
    liot_trace("[OLED] RAM-display command ret=%d\r\n", ret);
    ret = liot_lcd_send_cmd(s_oled, 0xA7, NULL, 0);
    liot_trace("[OLED] inverse-display command ret=%d\r\n", ret);

    /* This verified panel is clearest with bright background/dark text. */
    s_oled_ready = true;
    return 0;
}

bool openkit_mono_ready(void)
{
    return s_oled_ready && s_oled != NULL;
}

void openkit_mono_clear(void)
{
    if (s_oled_ready && s_oled != NULL)
    {
        oled_prepare_bus();
        /* The verified vendor SSD1306 path owns its framebuffer internally.
         * Keep drawing enabled even if a board backend reports a non-zero
         * transport value after accepting the operation. */
        (void)liot_lcd_clear_screen(s_oled, BLACK);
    }
}

void openkit_mono_point(uint32_t x, uint32_t y)
{
    if (openkit_mono_ready()) liot_lcd_draw_point(s_oled, x, y, WHITE);
}

void openkit_mono_present(void)
{
    if (s_oled_ready && s_oled != NULL)
    {
        oled_prepare_bus();
        (void)liot_lcd_refresh(s_oled);
    }
}
