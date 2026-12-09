#include "board_display.h"
#include "board_bus.h"
#include "board_config.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_touch.h"
#include "esp_log.h"

static const char *TAG = "phone_display";

static esp_err_t null_touch_read_data(esp_lcd_touch_handle_t tp)
{
    (void)tp;
    return ESP_OK;
}

static bool null_touch_get_xy(esp_lcd_touch_handle_t tp, uint16_t *x, uint16_t *y,
                              uint16_t *strength, uint8_t *point_num,
                              uint8_t max_point_num)
{
    (void)tp;
    (void)x;
    (void)y;
    (void)strength;
    (void)max_point_num;
    if (point_num != NULL) {
        *point_num = 0;
    }
    return false;
}

static esp_err_t null_touch_del(esp_lcd_touch_handle_t tp)
{
    (void)tp;
    return ESP_OK;
}

static struct esp_lcd_touch_s *null_touch_handle(void)
{
    static struct esp_lcd_touch_s s_null_touch = {
        .read_data = null_touch_read_data,
        .get_xy = null_touch_get_xy,
        .del = null_touch_del,
        .config = {0},
    };
    return &s_null_touch;
}

esp_err_t szpi_board_display_set_awake(bool awake)
{
    return gpio_set_level(LCD_PIN_BL,
                           awake ? LCD_BACKLIGHT_ON_LEVEL : LCD_BACKLIGHT_OFF_LEVEL);
}

esp_err_t szpi_board_display_init(szpi_board_display_t *display)
{
    if (display == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *display = (szpi_board_display_t){0};
    ESP_LOGW(TAG, "virtual display: no panel attached, UI renders headless");

    const gpio_config_t backlight = {
        .pin_bit_mask = 1ULL << LCD_PIN_BL,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&backlight), TAG, "backlight GPIO");
    ESP_RETURN_ON_ERROR(szpi_board_display_set_awake(false), TAG, "backlight off");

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
    const esp_lcd_panel_io_spi_config_t io = {
        .dc_gpio_num = LCD_PIN_DC,
        .cs_gpio_num = GPIO_NUM_NC,
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 2,
        .trans_queue_depth = 4,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(
                            (esp_lcd_spi_bus_handle_t)LCD_HOST, &io, &display->io),
                        TAG, "LCD panel IO");
    const esp_lcd_panel_dev_config_t panel = {
        .reset_gpio_num = GPIO_NUM_NC,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(display->io, &panel, &display->panel),
                        TAG, "ST7789 panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(display->panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(display->panel), TAG, "panel init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(display->panel, true), TAG, "panel invert");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(display->panel, LCD_SWAP_XY), TAG, "panel swap");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(display->panel, LCD_MIRROR_X, LCD_MIRROR_Y), TAG,
                        "panel mirror");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(display->panel, true), TAG, "panel on");

    display->touch = null_touch_handle();
    return ESP_OK;
}
