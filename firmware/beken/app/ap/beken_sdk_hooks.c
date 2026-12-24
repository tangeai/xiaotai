// SPDX-License-Identifier: MIT
/* Thin L7 Beken BK7258 SDK hooks bridging generated board pin routes
 * (xiaotai_sdk_managed.h) into port/beken/ and Armino SDK panel init. */
#include "beken_sdk_hooks.h"

#include <components/log.h>
#include <driver/gpio.h>
#include <driver/lcd.h>
#include <driver/lcd_spi.h>
#include <driver/qspi.h>
#include <string.h>

#include "bus_bk.h"
#include "xiaotai_sdk_managed.h"

#define TAG "xiaotai_bk_hooks"

static uint32_t resolve_i2c_controller(const char *bus_name)
{
    if (!bus_name) return 2U;
    if (strcmp(bus_name, "i2c0") == 0) return 0U;
    if (strcmp(bus_name, "i2c1") == 0) return 1U;
    return 2U; /* SIM_I2C1 on GPIO42/43 */
}

void xiaotai_beken_pre_assembly_boot(void)
{
#if defined(XIAOTAI_SDK_DISPLAY_SPI_ID)
    /* Single-panel ST7789 is driven via L6 hal/drivers/st7789 over XIAOTAI_CHIP_SPI. */
    (void)bus_bk_route_spi((uint32_t)XIAOTAI_SDK_DISPLAY_SPI_ID,
                           XIAOTAI_SDK_DISPLAY_MOSI_PIN, -1,
                           XIAOTAI_SDK_DISPLAY_SCLK_PIN);
#elif defined(XIAOTAI_SDK_DISPLAY_LEFT_BUS) && defined(XIAOTAI_SDK_DISPLAY_RIGHT_BUS)
    {
        const xiaotai_bk_display_route_t left = {
            .bus_id = (uint32_t)XIAOTAI_SDK_DISPLAY_LEFT_BUS,
            .dc_pin = XIAOTAI_SDK_DISPLAY_LEFT_DC_PIN,
            .reset_pin = XIAOTAI_SDK_DISPLAY_LEFT_RESET_PIN,
            .te_pin = -1,
            .clock_hz = 40000000U,
        };
        const xiaotai_bk_display_route_t right = {
            .bus_id = (uint32_t)XIAOTAI_SDK_DISPLAY_RIGHT_BUS,
            .dc_pin = XIAOTAI_SDK_DISPLAY_RIGHT_DC_PIN,
            .reset_pin = XIAOTAI_SDK_DISPLAY_RIGHT_RESET_PIN,
            .te_pin = -1,
            .clock_hz = 40000000U,
        };
        (void)xiaotai_bk_display_set_route(0U, &left);
        (void)xiaotai_bk_display_set_route(1U, &right);
    }
#endif

#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)
    {
        const uint32_t ctrl = resolve_i2c_controller(XIAOTAI_SDK_TOUCH_I2C_BUS);
        (void)bus_bk_route_i2c(ctrl, XIAOTAI_SDK_TOUCH_SDA_PIN,
                               XIAOTAI_SDK_TOUCH_SCL_PIN,
                               BUS_BK_I2C_SINGLE_MASTER);
    }
#endif

#if defined(XIAOTAI_SDK_CAMERA_MCLK_PIN)
    {
        const xiaotai_bk_camera_pins_t cam_pins = {
#if defined(XIAOTAI_SDK_TOUCH_I2C_BUS) && defined(XIAOTAI_SDK_TOUCH_SHARED_WITH_CAMERA_SCCB) && XIAOTAI_SDK_TOUCH_SHARED_WITH_CAMERA_SCCB
            .sccb_controller = resolve_i2c_controller(XIAOTAI_SDK_TOUCH_I2C_BUS),
#else
            .sccb_controller = 2U,
#endif
            .scl_pin = XIAOTAI_SDK_CAMERA_SCCB_SCL_PIN,
            .sda_pin = XIAOTAI_SDK_CAMERA_SCCB_SDA_PIN,
            .pwdn_pin = XIAOTAI_SDK_CAMERA_PWDN_PIN,
            .reset_pin = XIAOTAI_SDK_CAMERA_RESET_PIN,
            .power_pin = XIAOTAI_SDK_CAMERA_POWER_PIN,
        };
        (void)xiaotai_bk_camera_set_pins(0U, &cam_pins);
    }
#endif
}

const xiaotai_chip_cap_t *xiaotai_beken_chip_query(uint32_t id)
{
    return xiaotai_chip_query(id);
}

xiaotai_err_t xiaotai_beken_gpio_set_pull(uint32_t pin, bool pullup)
{
    if (pin >= 56U) return XIAOTAI_ERR_INVALID_ARG;
    const gpio_id_t id = (gpio_id_t)pin;
    bk_err_t rc = pullup ? bk_gpio_enable_pull(id) : bk_gpio_disable_pull(id);
    if (rc == BK_OK && pullup) {
        rc = bk_gpio_pull_up(id);
    }
    return rc == BK_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_beken_dual_eye_panel_init(uint32_t left_bus, int left_reset, int left_dc,
                                                uint32_t right_bus, int right_reset, int right_dc)
{
#if defined(CONFIG_LCD_SPI_GC9D01) && CONFIG_LCD_SPI_GC9D01
    if (left_bus == right_bus || left_reset < 0 || left_dc < 0 || right_reset < 0 || right_dc < 0) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const bk_err_t qrc = bk_qspi_driver_init();
    if (qrc != BK_OK) return XIAOTAI_FAIL;
    const lcd_device_t *device = get_lcd_device_by_name("gc9d01");
    if (!device || !device->spi || device->width != 160U || device->height != 160U) {
        BK_LOGE(TAG, "gc9d01 panel descriptor unavailable\n");
        return XIAOTAI_ERR_NOT_FOUND;
    }
    lcd_spi_t spi = *device->spi;
    spi.clk = LCD_QSPI_40M;
    lcd_device_t panel = *device;
    panel.spi = &spi;
    bk_lcd_spi_init((uint8_t)left_bus, &panel, (uint8_t)left_reset, (uint8_t)left_dc);
    bk_lcd_spi_init((uint8_t)right_bus, &panel, (uint8_t)right_reset, (uint8_t)right_dc);
    return XIAOTAI_OK;
#else
    (void)left_bus;
    (void)left_reset;
    (void)left_dc;
    (void)right_bus;
    (void)right_reset;
    (void)right_dc;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_beken_camera_request_keyframe(xiaotai_stream_t *stream)
{
    return xiaotai_bk_camera_request_keyframe(stream);
}
