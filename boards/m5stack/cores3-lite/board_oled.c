#include "board_oled.h"
#include "board_config.h"
#include "starter_oled_text.h"

#include "esp_lcd_io_i2c.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"

static i2c_master_bus_handle_t s_port_a;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;

void cores3_board_oled_stop(void)
{
    if (s_panel != NULL) {
        (void)esp_lcd_panel_disp_on_off(s_panel, false);
        (void)esp_lcd_panel_del(s_panel);
        s_panel = NULL;
    }
    if (s_io != NULL) {
        (void)esp_lcd_panel_io_del(s_io);
        s_io = NULL;
    }
    if (s_port_a != NULL) {
        (void)i2c_del_master_bus(s_port_a);
        s_port_a = NULL;
    }
}

int cores3_board_oled_write_page(void *context, unsigned y, const uint8_t *pixels)
{
    (void)context;
    return esp_lcd_panel_draw_bitmap(s_panel, 0, y, STARTER_OLED_WIDTH, y + 8U, pixels);
}

esp_err_t cores3_board_oled_start(void)
{
    const i2c_master_bus_config_t bus = {
        .i2c_port = BOARD_PORT_A_I2C,
        .sda_io_num = BOARD_PORT_A_SDA,
        .scl_io_num = BOARD_PORT_A_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
    };
    esp_err_t err = i2c_new_master_bus(&bus, &s_port_a);
    if (err != ESP_OK) return err;

    /* An ACK verifies presence only. This SKU declares SSD1306 explicitly. */
    err = i2c_master_probe(s_port_a, BOARD_STATUS_OLED_ADDRESS, 50);
    if (err == ESP_OK) {
        const esp_lcd_panel_io_i2c_config_t io = {
            .dev_addr = BOARD_STATUS_OLED_ADDRESS,
            .control_phase_bytes = 1,
            .dc_bit_offset = 6,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 8,
            .scl_speed_hz = BOARD_STATUS_OLED_I2C_HZ,
            .transaction_timeout_ms = 50,
        };
        err = esp_lcd_new_panel_io_i2c(s_port_a, &io, &s_io);
    }
    if (err == ESP_OK) {
        esp_lcd_panel_ssd1306_config_t oled = {.height = STARTER_OLED_HEIGHT};
        const esp_lcd_panel_dev_config_t panel = {
            .reset_gpio_num = GPIO_NUM_NC,
            .bits_per_pixel = 1,
            .vendor_config = &oled,
        };
        err = esp_lcd_new_panel_ssd1306(s_io, &panel, &s_panel);
    }
    if (err == ESP_OK) err = esp_lcd_panel_reset(s_panel);
    if (err == ESP_OK) err = esp_lcd_panel_init(s_panel);

    /* Skip alternate pages during status updates. Clear them once here. */
    const uint8_t blank[STARTER_OLED_WIDTH] = {0};
    for (unsigned y = 0; err == ESP_OK && y < STARTER_OLED_HEIGHT; y += 8U) {
        err = cores3_board_oled_write_page(NULL, y, blank);
    }
    if (err == ESP_OK) err = esp_lcd_panel_disp_on_off(s_panel, true);
    if (err != ESP_OK) cores3_board_oled_stop();
    return err;
}
