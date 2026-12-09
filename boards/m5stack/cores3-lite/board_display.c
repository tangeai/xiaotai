/* Panel command tables adapted from M5GFX / LovyanGFX (FreeBSD).
 * Copyright and license: boards/m5stack/cores3-lite/THIRD_PARTY.md. */
#include "board_display.h"
#include "starter_s3_text_display.h"
#include "board_config.h"
#if BOARD_HAS_SSD1306_TEXT
#include "board_oled.h"
#endif
#include "board_power.h"
#include "board_bus.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_io_i2c.h"
#include "esp_lcd_touch_ft5x06.h"
static const char *TAG = "cores3_display";
esp_err_t szpi_board_display_set_awake(bool awake)
{
    return cores3_board_backlight(awake);
}
static const ili9341_lcd_init_cmd_t s_panel_init[] = {
    {0xc8, (const uint8_t[]){0xff,0x93,0x42}, 3, 0},
    {0xc0, (const uint8_t[]){0x12,0x12}, 2, 0},
    {0xc1, (const uint8_t[]){0x03}, 1, 0},
    {0xc5, (const uint8_t[]){0xf2}, 1, 0},
    {0xb0, (const uint8_t[]){0xe0}, 1, 0},
    {0xf6, (const uint8_t[]){0x01,0x00,0x00}, 3, 0},
    {0xe0, (const uint8_t[]){0x00,0x0c,0x11,0x04,0x11,0x08,0x37,0x89,0x4c,0x06,0x0c,0x0a,0x2e,0x34,0x0f}, 15, 0},
    {0xe1, (const uint8_t[]){0x00,0x0b,0x11,0x05,0x13,0x09,0x33,0x67,0x48,0x07,0x0e,0x0b,0x2e,0x33,0x0f}, 15, 0},
    {0xb6, (const uint8_t[]){0x08,0x82,0x1d,0x04}, 4, 0},
    {0x38, NULL, 0, 0}, {0x11, NULL, 0, 120},
};



#if BOARD_LCD_ID_READBACK
/* CoreS3 uses GPIO37 as bidirectional LCD SDA, with GPIO35 as D/C.
 * M5GFX 0.2.19 reads RDDID (0x04) with one turnaround clock, checking ID1
 * 0xe3 for ILI9342. Keep this opt-in on the board with that known wiring. */
static esp_err_t probe_ili9342c(void)
{
    const spi_device_interface_config_t probe = {
        .clock_speed_hz = 1000000,
        .mode = 0,
        .spics_io_num = LCD_PIN_CS,
        .queue_size = 1,
        .flags = SPI_DEVICE_HALFDUPLEX | SPI_DEVICE_3WIRE | SPI_DEVICE_NO_DUMMY,
    };
    spi_device_handle_t device;
    ESP_RETURN_ON_ERROR(gpio_set_direction(LCD_PIN_DC, GPIO_MODE_OUTPUT),
                        TAG, "probe D/C direction");
    ESP_RETURN_ON_ERROR(spi_bus_add_device(LCD_HOST, &probe, &device),
                        TAG, "probe SPI device");
    esp_err_t err = spi_device_acquire_bus(device, portMAX_DELAY);
    if (err == ESP_OK) {
        // Isolated bus during boot. A single fixed-length command and read
        // use the master's own clock and cannot wait on the LCD to respond.
        spi_transaction_t command = {
            .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_CS_KEEP_ACTIVE,
            .length = 8,
            .tx_data = {0x04},
        };
        spi_transaction_ext_t response = {
            .base = {
                .flags = SPI_TRANS_VARIABLE_DUMMY | SPI_TRANS_USE_RXDATA,
                .rxlength = 32,
            },
            .dummy_bits = 1,
        };
        gpio_set_level(LCD_PIN_DC, 0);
        err = spi_device_polling_transmit(device, &command);
        gpio_set_level(LCD_PIN_DC, 1);
        if (err == ESP_OK) err = spi_device_polling_transmit(device, &response.base);
        spi_device_release_bus(device);
        if (err == ESP_OK && response.base.rx_data[0] != 0xe3) {
            ESP_LOGW(TAG, "unsupported LCD ID1=0x%02x", response.base.rx_data[0]);
            err = ESP_ERR_NOT_SUPPORTED;
        }
    }
    esp_err_t remove_err = spi_bus_remove_device(device);
    return err != ESP_OK ? err : remove_err;
}
#endif

static esp_err_t display_start(szpi_board_display_t *display)
{
    ESP_RETURN_ON_ERROR(cores3_board_backlight(false), TAG, "backlight off");
    ESP_RETURN_ON_ERROR(cores3_board_lcd_reset(), TAG, "LCD hardware reset");

    const spi_bus_config_t bus = {
        .sclk_io_num = LCD_PIN_SCLK,
        .mosi_io_num = LCD_PIN_MOSI,
        .miso_io_num = GPIO_NUM_NC,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = LCD_H_RES * LCD_DRAW_LINES * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO),
                        TAG, "LCD SPI bus");
    display->spi_initialized = true;
#if BOARD_LCD_ID_READBACK
    ESP_RETURN_ON_ERROR(probe_ili9342c(), TAG, "LCD ID probe");
#endif
    const esp_lcd_panel_io_spi_config_t io = {
        .dc_gpio_num = LCD_PIN_DC,
        .cs_gpio_num = LCD_PIN_CS,
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 4,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(
                            (esp_lcd_spi_bus_handle_t)LCD_HOST, &io, &display->io),
                        TAG, "LCD panel IO");
    /* Use only the ILI9342C power and gamma command table. */
    ili9341_vendor_config_t vendor = {
        .init_cmds = s_panel_init, .init_cmds_size = sizeof(s_panel_init)/sizeof(s_panel_init[0]),
    };
    const esp_lcd_panel_dev_config_t panel = {
        .reset_gpio_num = GPIO_NUM_NC,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
        .bits_per_pixel = LCD_COLOR_BITS,
        .vendor_config = &vendor,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_ili9341(display->io, &panel, &display->panel),
                        TAG, "ILI9342 panel transport");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(display->panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(szpi_board_select_lcd(true), TAG, "cannot select LCD");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(display->panel), TAG, "panel init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(display->panel, true), TAG,
                        "panel invert");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(display->panel, LCD_SWAP_XY), TAG, "panel swap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(display->panel, LCD_MIRROR_X, LCD_MIRROR_Y), TAG, "panel mirror");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(display->panel, true), TAG, "panel on");

    return ESP_OK;
}

static esp_err_t touch_start(szpi_board_display_t *display)
{
    esp_lcd_panel_io_i2c_config_t touch_io_config =
        ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    /* Reuse the board's sole driver_ng I2C0 master.  Touch must never create
     * the deprecated panel-IO v1 path because it conflicts before app_main. */
    touch_io_config.scl_speed_hz = TOUCH_I2C_HZ;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(
                            szpi_board_i2c_bus(), &touch_io_config, &display->touch_io),
                        TAG, "touch I2C IO");
    const esp_lcd_touch_config_t touch = {
        /* esp_lcd_touch 1.2.1 mirrors as max - raw: maxima are inclusive. */
        .x_max = LCD_NATIVE_H_RES - 1,
        .y_max = LCD_NATIVE_V_RES - 1,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,
        .levels = {.reset = 0, .interrupt = 0},
        .flags = {.swap_xy = LCD_SWAP_XY, .mirror_x = LCD_MIRROR_X, .mirror_y = LCD_MIRROR_Y},
    };
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_ft5x06(display->touch_io, &touch, &display->touch),
                        TAG, "FT6336 touch");

    ESP_LOGI(TAG, "LCD %s native=%dx%d UI=%dx%d swap_xy=%d mirror=%d/%d",
             "ILI9342C", LCD_NATIVE_H_RES, LCD_NATIVE_V_RES,
             LCD_H_RES, LCD_V_RES, LCD_SWAP_XY, LCD_MIRROR_X, LCD_MIRROR_Y);
    return ESP_OK;
}

void szpi_board_display_release_touch(szpi_board_display_t *display)
{
    if (display->touch != NULL) {
        (void)esp_lcd_touch_del(display->touch);
        display->touch = NULL;
    }
    if (display->touch_io != NULL) {
        (void)esp_lcd_panel_io_del(display->touch_io);
        display->touch_io = NULL;
    }
}

void szpi_board_display_deinit(szpi_board_display_t *display)
{
    szpi_board_display_release_touch(display);
    (void)szpi_board_display_set_awake(false);
    if (display->panel != NULL) (void)esp_lcd_panel_del(display->panel);
    if (display->io != NULL) (void)esp_lcd_panel_io_del(display->io);
    if (display->spi_initialized) {
        (void)spi_bus_free(LCD_HOST);
        (void)gpio_reset_pin(LCD_PIN_DC);
    }
    *display = (szpi_board_display_t){0};
}

esp_err_t szpi_board_display_init(szpi_board_display_t *display)
{
    if (display == NULL) return ESP_ERR_INVALID_ARG;
    *display = (szpi_board_display_t){0};
    esp_err_t err = display_start(display);
    if (err != ESP_OK) {
        szpi_board_display_deinit(display);
        return err;
    }
    if (!BOARD_HAS_TOUCH) return ESP_OK;
    err = touch_start(display);
    if (err != ESP_OK) {
        szpi_board_display_release_touch(display);
        ESP_LOGW(TAG, "touch unavailable: %s", esp_err_to_name(err));
    }
    return ESP_OK;
}

const starter_s3_text_display_t *starter_s3_board_text_display(void)
{
#if BOARD_HAS_SSD1306_TEXT
    return cores3_ssd1306_text_display();
#else
    return NULL;
#endif
}
