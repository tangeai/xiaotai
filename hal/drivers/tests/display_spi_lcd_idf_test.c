// SPDX-License-Identifier: MIT
/* Host regression tests for hal/drivers/esp-idf/display_spi_lcd.c:
 * - active-low and active-high LEDC PWM duty polarity and full-scale 0..1024 DC;
 * - close/rollback ledc_stop idle level without double inversion;
 * - direct fixed-level GPIO backlight mode (backlight_hz == 0);
 * - external CS hook ordering for cs_pin < 0 (after panel_reset, before panel_init)
 *   and rollback deselection before spi_bus_free;
 * - native CS (cs_pin >= 0) never invoking the external CS hook. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "display_spi_lcd_esp.h"
#include "xiaotai/drivers/display_ili9342c.h"
#include "xiaotai/drivers/display_st7789.h"
#include "esp_lcd_panel_st7789.h"
#include "i2c_bus_esp.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "display_dma_idf.h"

enum {
    EV_GPIO_CFG = 1,
    EV_GPIO_SET,
    EV_LEDC_TIMER,
    EV_LEDC_CHAN,
    EV_LEDC_DUTY,
    EV_LEDC_UPDATE,
    EV_LEDC_STOP,
    EV_SPI_INIT,
    EV_SPI_FREE,
    EV_IO_NEW,
    EV_IO_DEL,
    EV_PANEL_NEW,
    EV_PANEL_DEL,
    EV_PANEL_RESET,
    EV_EXT_CS_ON,
    EV_EXT_CS_OFF,
    EV_PANEL_INIT,
    EV_PANEL_INVERT,
    EV_PANEL_SWAP,
    EV_PANEL_MIRROR,
    EV_PANEL_DISP_ON,
    EV_LIGHT_OFF,
    EV_LIGHT_ON,
    EV_CMD,
    EV_WAIT,
};

static struct {
    int events[64];
    size_t count;
    int gpio_pin;
    uint32_t gpio_level;
    unsigned gpio_configs;
    unsigned ledc_timers;
    unsigned ledc_channels;
    unsigned ledc_stops;
    ledc_channel_config_t last_ledc_ch;
    uint32_t last_duty;
    uint32_t last_stop_idle;
    int ext_cs_calls;
    bool ext_cs_selected;
    bool fail_panel_init;
    bool fail_ext_cs;
    bool fail_touch;
    bool fail_light;
    bool fail_dma;
    int fail_cmd;
    uint8_t commands[20];
    size_t sent;
    unsigned waits, draws;
    int last_y;
    const void *last_pixels;
    void *strip;
} s_hw;

static void record(int ev)
{
    assert(s_hw.count < sizeof(s_hw.events) / sizeof(s_hw.events[0]));
    s_hw.events[s_hw.count++] = ev;
}

static int find_event(int ev)
{
    for (size_t i = 0; i < s_hw.count; ++i) {
        if (s_hw.events[i] == ev) return (int)i;
    }
    return -1;
}

static void reset_hw(void)
{
    memset(&s_hw, 0, sizeof(s_hw));
    s_hw.gpio_pin = -1;
}

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (kind == XIAOTAI_MEM_DMA && s_hw.fail_dma) return NULL;
    void *block = calloc(count, size);
    if (kind == XIAOTAI_MEM_DMA) {
        assert(!s_hw.strip && count * size <= 4096);
        s_hw.strip = block;
    }
    return block;
}

void xiaotai_mem_free(void *ptr)
{
    assert(!ptr || ptr != dma.pending);
    if (ptr == s_hw.strip) s_hw.strip = NULL;
    free(ptr);
}
uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *bus) { (void)bus; return 100000u; }
void *xiaotai_i2c_bus_native(xiaotai_i2c_bus_t *bus) { return bus; }

void vTaskDelay(unsigned ticks) { (void)ticks; }
SemaphoreHandle_t xSemaphoreCreateBinary(void) { return (SemaphoreHandle_t)(uintptr_t)0x1001u; }

esp_err_t gpio_config(const gpio_config_t *config)
{
    assert(config);
    ++s_hw.gpio_configs;
    record(EV_GPIO_CFG);
    return ESP_OK;
}

esp_err_t gpio_set_level(int pin, uint32_t level)
{
    s_hw.gpio_pin = pin;
    s_hw.gpio_level = level;
    record(EV_GPIO_SET);
    return ESP_OK;
}

esp_err_t ledc_timer_config(const ledc_timer_config_t *config)
{
    assert(config && config->freq_hz > 0);
    ++s_hw.ledc_timers;
    record(EV_LEDC_TIMER);
    return ESP_OK;
}

esp_err_t ledc_channel_config(const ledc_channel_config_t *config)
{
    assert(config);
    ++s_hw.ledc_channels;
    s_hw.last_ledc_ch = *config;
    s_hw.last_duty = config->duty;
    record(EV_LEDC_CHAN);
    return ESP_OK;
}

esp_err_t ledc_set_duty(int speed_mode, int channel, uint32_t duty)
{
    (void)speed_mode;
    (void)channel;
    s_hw.last_duty = duty;
    record(EV_LEDC_DUTY);
    return ESP_OK;
}

esp_err_t ledc_update_duty(int speed_mode, int channel)
{
    (void)speed_mode;
    (void)channel;
    record(EV_LEDC_UPDATE);
    return ESP_OK;
}

esp_err_t ledc_stop(int speed_mode, int channel, uint32_t idle_level)
{
    (void)speed_mode;
    (void)channel;
    ++s_hw.ledc_stops;
    s_hw.last_stop_idle = idle_level;
    record(EV_LEDC_STOP);
    return ESP_OK;
}

esp_err_t spi_bus_initialize(int host, const spi_bus_config_t *config, int dma_chan)
{
    (void)host;
    (void)config;
    (void)dma_chan;
    record(EV_SPI_INIT);
    return ESP_OK;
}

esp_err_t spi_bus_free(int host)
{
    (void)host;
    record(EV_SPI_FREE);
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_io_spi(esp_lcd_spi_bus_handle_t bus, const esp_lcd_panel_io_spi_config_t *config,
                                   esp_lcd_panel_io_handle_t *out)
{
    (void)bus;
    *out = (esp_lcd_panel_io_handle_t)(uintptr_t)0x2001u;
    dma.config = *config;
    dma.io = *out;
    record(EV_IO_NEW);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io)
{
    (void)io;
    record(EV_IO_DEL);
    return ESP_OK;
}

static esp_err_t fake_new_panel(const esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config,
                                esp_lcd_panel_handle_t *panel)
{
    (void)io;
    (void)config;
    *panel = (esp_lcd_panel_handle_t)(uintptr_t)0x3001u;
    record(EV_PANEL_NEW);
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_st7789(esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config,
                                    esp_lcd_panel_handle_t *panel)
{
    assert(config->bits_per_pixel == 16 && config->rgb_ele_order == LCD_RGB_ELEMENT_ORDER_BGR);
    return fake_new_panel(io, config, panel);
}

void xiaotai_delay_ms(uint32_t ms)
{
    assert(ms >= 120);
    ++s_hw.waits;
    record(EV_WAIT);
}

esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int cmd, const void *data, size_t bytes)
{
    assert(io && s_hw.sent < sizeof(s_hw.commands));
    s_hw.commands[s_hw.sent++] = (uint8_t)cmd;
    record(EV_CMD);
    if (cmd == 0xb0) assert(bytes == 1 && *(const uint8_t *)data == 0xe0);
    if (cmd == 0xc8) assert(bytes == 3 && memcmp(data, "\xff\x93\x42", 3) == 0);
    if (cmd == 0x3a) assert(bytes == 1 && *(const uint8_t *)data == 0x55);
    if (cmd == 0x11 || cmd == 0x38) assert(!bytes);
    return cmd == s_hw.fail_cmd ? ESP_ERR_TIMEOUT : ESP_OK;
}

esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t panel)
{
    (void)panel;
    record(EV_PANEL_DEL);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t panel)
{
    (void)panel;
    record(EV_PANEL_RESET);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t panel)
{
    (void)panel;
    record(EV_PANEL_INIT);
    return s_hw.fail_panel_init ? ESP_FAIL : ESP_OK;
}

esp_err_t esp_lcd_panel_invert_color(esp_lcd_panel_handle_t panel, bool invert)
{
    (void)panel;
    (void)invert;
    record(EV_PANEL_INVERT);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_swap_xy(esp_lcd_panel_handle_t panel, bool swap)
{
    (void)panel;
    (void)swap;
    record(EV_PANEL_SWAP);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_mirror(esp_lcd_panel_handle_t panel, bool mirror_x, bool mirror_y)
{
    (void)panel;
    (void)mirror_x;
    (void)mirror_y;
    record(EV_PANEL_MIRROR);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t panel, bool on)
{
    (void)panel;
    (void)on;
    record(EV_PANEL_DISP_ON);
    return ESP_OK;
}

esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x0, int y0, int x1, int y1, const void *color)
{
    (void)panel;
    (void)x0;
    ++s_hw.draws;
    s_hw.last_y = y0;
    s_hw.last_pixels = color;
    (void)x1;
    (void)y1;
    return dma_submit(color);
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                    i2c_master_dev_handle_t *out)
{
    (void)bus;
    (void)config;
    *out = (i2c_master_dev_handle_t)(uintptr_t)0x4001u;
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t dev) { (void)dev; return ESP_OK; }

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *tx, size_t tx_size,
                                      uint8_t *rx, size_t rx_size, int timeout_ms)
{
    (void)dev;
    (void)tx;
    (void)tx_size;
    (void)timeout_ms;
    if (s_hw.fail_touch) return ESP_FAIL;
    memset(rx, 0x11, rx_size);
    return ESP_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz, void **out_dev)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address, .scl_speed_hz = hz,
    };
    i2c_master_dev_handle_t dev = NULL;
    const esp_err_t err = i2c_master_bus_add_device(xiaotai_i2c_bus_native(bus), &cfg, &dev);
    if (err != ESP_OK) return XIAOTAI_FAIL;
    *out_dev = dev;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *bus, void *dev)
{
    (void)bus;
    return i2c_master_bus_rm_device((i2c_master_dev_handle_t)dev) == ESP_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms)
{
    (void)bus;
    return i2c_master_transmit_receive((i2c_master_dev_handle_t)dev, tx, tx_size, rx, rx_size, timeout_ms) == ESP_OK
               ? XIAOTAI_OK : XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected);
xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected)
{
    ++s_hw.ext_cs_calls;
    record(selected ? EV_EXT_CS_ON : EV_EXT_CS_OFF);
    if (selected && s_hw.fail_ext_cs) return XIAOTAI_FAIL;
    s_hw.ext_cs_selected = selected;
    return XIAOTAI_OK;
}

static xiaotai_display_spi_lcd_config_t base_config(void)
{
    return (xiaotai_display_spi_lcd_config_t){
        .spi_host = 2,
        .sclk_pin = 41,
        .mosi_pin = 40,
        .cs_pin = -1,
        .dc_pin = 39,
        .reset_pin = -1,
        .hz = 80000000u,
        .spi_mode = 2,
        .native_width = 240,
        .native_height = 320,
        .invert = true,
        .swap_xy = true,
        .mirror_x = true,
        .transfer_pixels = 320u * 10u,
        .backlight_pin = 42,
        .backlight_active_low = true,
        .backlight_hz = 0,
    };
}

static void test_active_low_gpio_and_ext_cs_sequence(void)
{
    reset_hw();
    const xiaotai_display_spi_lcd_config_t cfg = base_config();
    const xiaotai_display_t *disp = NULL;
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7789", fake_new_panel, NULL, &disp) == XIAOTAI_OK);
    assert((disp->desc.flags & XIAOTAI_DISPLAY_DIMMABLE) == 0u);

    assert(disp->open(disp->self, NULL) == XIAOTAI_OK);
    assert(s_hw.ledc_timers == 0 && s_hw.ledc_channels == 0);
    assert(s_hw.gpio_configs == 1 && s_hw.gpio_pin == 42 && s_hw.gpio_level == 1u);
    assert(s_hw.ext_cs_calls == 1 && s_hw.ext_cs_selected);

    /* Strict hardware ordering: backlight off before SPI/panel; external CS after panel_reset and before panel_init. */
    const int i_gpio = find_event(EV_GPIO_CFG);
    const int i_spi = find_event(EV_SPI_INIT);
    const int i_io = find_event(EV_IO_NEW);
    const int i_panel = find_event(EV_PANEL_NEW);
    const int i_reset = find_event(EV_PANEL_RESET);
    const int i_cs = find_event(EV_EXT_CS_ON);
    const int i_init = find_event(EV_PANEL_INIT);
    const int i_on = find_event(EV_PANEL_DISP_ON);
    assert(i_gpio >= 0 && i_gpio < i_spi);
    assert(i_spi < i_io && i_io < i_panel && i_panel < i_reset);
    assert(i_reset < i_cs && i_cs < i_init && i_init < i_on);

    /* Active-low GPIO42: percent > 0 drives solid LOW (0), percent == 0 drives solid HIGH (1). */
    assert(disp->set_backlight(disp->self, 100u) == XIAOTAI_OK);
    assert(s_hw.gpio_pin == 42 && s_hw.gpio_level == 0u);
    assert(disp->set_backlight(disp->self, 1u) == XIAOTAI_OK);
    assert(s_hw.gpio_level == 0u);
    assert(disp->set_backlight(disp->self, 0u) == XIAOTAI_OK);
    assert(s_hw.gpio_level == 1u);
    assert(disp->set_backlight(disp->self, 101u) == XIAOTAI_ERR_INVALID_ARG);
    free(disp->self);
}

static void test_active_low_pwm_no_double_invert(void)
{
    reset_hw();
    xiaotai_display_spi_lcd_config_t cfg = base_config();
    cfg.backlight_hz = 5000u;
    cfg.backlight_timer = 0;
    cfg.backlight_channel = 0;
    const xiaotai_display_t *disp = NULL;
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7789", fake_new_panel, NULL, &disp) == XIAOTAI_OK);
    assert((disp->desc.flags & XIAOTAI_DISPLAY_DIMMABLE) != 0u);

    assert(disp->open(disp->self, NULL) == XIAOTAI_OK);
    assert(s_hw.ledc_timers == 1 && s_hw.ledc_channels == 1);
    /* Software polarity inversion avoids GPIO matrix output_invert + ledc_stop double-inversion:
     * active-low OFF = duty 1024 (100% static HIGH), output_invert = 0. */
    assert(s_hw.last_ledc_ch.flags.output_invert == 0u);
    assert(s_hw.last_ledc_ch.duty == 1024u);

    assert(disp->set_backlight(disp->self, 100u) == XIAOTAI_OK);
    assert(s_hw.last_duty == 0u);
    assert(disp->set_backlight(disp->self, 50u) == XIAOTAI_OK);
    assert(s_hw.last_duty == 512u);
    assert(disp->set_backlight(disp->self, 0u) == XIAOTAI_OK);
    assert(s_hw.last_duty == 1024u);
    free(disp->self);

    /* Rollback on active-low PWM must stop at physical HIGH (idle_level = 1) with output_invert = 0. */
    reset_hw();
    s_hw.fail_panel_init = true;
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7789", fake_new_panel, NULL, &disp) == XIAOTAI_OK);
    assert(disp->open(disp->self, NULL) == XIAOTAI_FAIL);
    assert(s_hw.ledc_stops == 1 && s_hw.last_stop_idle == 1u);
    assert(!s_hw.ext_cs_selected);
    assert(find_event(EV_EXT_CS_OFF) >= 0 && find_event(EV_EXT_CS_OFF) < find_event(EV_SPI_FREE));
    free(disp->self);
}

static void test_active_high_pwm_and_native_cs(void)
{
    reset_hw();
    xiaotai_display_spi_lcd_config_t cfg = base_config();
    cfg.cs_pin = 23;
    cfg.native_width = 320;
    cfg.native_height = 480;
    cfg.transfer_pixels = 19200;
    cfg.backlight_pin = 28;
    cfg.backlight_active_low = false;
    cfg.backlight_hz = 5000u;
    cfg.backlight_timer = 1;
    cfg.backlight_channel = 1;
    const xiaotai_display_t *disp = NULL;
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7796", fake_new_panel, NULL, &disp) == XIAOTAI_OK);
    assert((disp->desc.flags & XIAOTAI_DISPLAY_DIMMABLE) != 0u);

    assert(disp->open(disp->self, NULL) == XIAOTAI_OK);
    assert(s_hw.ext_cs_calls == 0);
    test_dma_lifetime(disp, false);
    assert(s_hw.last_ledc_ch.flags.output_invert == 0u);
    assert(s_hw.last_ledc_ch.duty == 0u);

    assert(disp->set_backlight(disp->self, 100u) == XIAOTAI_OK);
    assert(s_hw.last_duty == 1024u);
    assert(disp->set_backlight(disp->self, 50u) == XIAOTAI_OK);
    assert(s_hw.last_duty == 512u);
    assert(disp->set_backlight(disp->self, 0u) == XIAOTAI_OK);
    assert(s_hw.last_duty == 0u);
    xiaotai_mem_free(s_hw.strip);
    free(disp->self);

    /* Rollback on active-high PWM must stop at physical LOW (idle_level = 0) and never touch external CS. */
    reset_hw();
    s_hw.fail_panel_init = true;
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7796", fake_new_panel, NULL, &disp) == XIAOTAI_OK);
    assert(disp->open(disp->self, NULL) == XIAOTAI_FAIL);
    assert(s_hw.ext_cs_calls == 0);
    assert(s_hw.ledc_stops == 1 && s_hw.last_stop_idle == 0u);
    free(disp->self);
}

static void test_ext_cs_failure_skips_panel_init(void)
{
    reset_hw();
    s_hw.fail_ext_cs = true;
    const xiaotai_display_spi_lcd_config_t cfg = base_config();
    const xiaotai_display_t *disp = NULL;
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7789", fake_new_panel, NULL, &disp) == XIAOTAI_OK);
    assert(disp->open(disp->self, NULL) == XIAOTAI_FAIL);
    assert(find_event(EV_PANEL_INIT) < 0);
    assert(find_event(EV_EXT_CS_OFF) < 0);
    assert(s_hw.gpio_level == 1u);
    free(disp->self);
}

static xiaotai_err_t switch_light(void *ctx, bool on)
{
    assert(ctx == &s_hw);
    record(on ? EV_LIGHT_ON : EV_LIGHT_OFF);
    return s_hw.fail_light ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
}

static void test_board_switch(void)
{
    reset_hw();
    xiaotai_display_spi_lcd_config_t cfg = base_config();
    cfg.bgr = true;
    cfg.transfer_pixels = 65536;
    cfg.backlight = switch_light;
    cfg.backlight_ctx = &s_hw;
    const xiaotai_display_t sentinel = {0};
    const xiaotai_display_t *d = &sentinel;
    assert(xiaotai_display_st7789_create(&cfg, &d) == XIAOTAI_ERR_INVALID_ARG && d == &sentinel);
    cfg.backlight_hz = 5000;
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7796", fake_new_panel, NULL, &d) == XIAOTAI_ERR_INVALID_ARG);
    cfg.backlight_pin = -1;
    assert(xiaotai_display_st7789_create(&cfg, &d) == XIAOTAI_OK);
    assert(s_hw.count == 0 && !(d->desc.flags & XIAOTAI_DISPLAY_DIMMABLE));
    assert(d->set_backlight(d->self, 1) == XIAOTAI_ERR_INVALID_STATE);
    s_hw.fail_light = true;
    assert(d->open(d->self, NULL) == XIAOTAI_ERR_TIMEOUT && find_event(EV_SPI_INIT) < 0);
    reset_hw();
    s_hw.fail_panel_init = true;
    assert(d->open(d->self, NULL) == XIAOTAI_FAIL);
    assert(s_hw.events[0] == EV_LIGHT_OFF && s_hw.events[s_hw.count - 1] == EV_LIGHT_OFF);
    reset_hw();
    assert(d->open(d->self, NULL) == XIAOTAI_OK);
    assert(s_hw.events[0] == EV_LIGHT_OFF && find_event(EV_PANEL_INIT) > 0 && find_event(EV_LIGHT_ON) < 0);
    assert(!s_hw.gpio_configs && !s_hw.ledc_timers);
    /* One column on a panel with a >= 64K-pixel transfer budget. */
    const xiaotai_rect_t dot = {.width = 1, .height = 1};
    const uint16_t pixel = 0;
    s_hw.fail_dma = true;
    assert(d->present(d->self, &dot, &pixel) == XIAOTAI_ERR_NO_MEM && !s_hw.draws);
    s_hw.fail_dma = false;
    assert(d->present(d->self, &dot, &pixel) == XIAOTAI_OK && s_hw.draws == 1);
    test_dma_lifetime(d, false);
    assert(d->set_backlight(d->self, 1) == XIAOTAI_OK && s_hw.events[s_hw.count - 1] == EV_LIGHT_ON);
    assert(d->set_backlight(d->self, 0) == XIAOTAI_OK && s_hw.events[s_hw.count - 1] == EV_LIGHT_OFF);
    s_hw.fail_light = true;
    assert(d->set_backlight(d->self, 100) == XIAOTAI_ERR_TIMEOUT);
    assert(d->set_backlight(d->self, 101) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_mem_free(s_hw.strip);
    free(d->self);
}

static void check_report(void *ctx, const char *line)
{
    assert(strstr(line, "ili9342c 240x320") && strstr(line, "open"));
    *(bool *)ctx = true;
}

static void test_ili9342c(void)
{
    reset_hw();
    xiaotai_display_ili9342c_config_t cfg = base_config();
    const xiaotai_display_t sentinel = {0};
    const xiaotai_display_t *d = &sentinel;
    assert(xiaotai_display_ili9342c_create(NULL, &d) == XIAOTAI_ERR_INVALID_ARG);
    cfg.native_height = 240;
    assert(xiaotai_display_ili9342c_create(&cfg, &d) == XIAOTAI_ERR_INVALID_ARG);
    cfg.native_width = 320;
    cfg.native_height = 320;
    assert(xiaotai_display_ili9342c_create(&cfg, &d) == XIAOTAI_ERR_INVALID_ARG);
    cfg.native_height = 240;
    cfg.bgr = true;
    cfg.cs_pin = 3;
    cfg.backlight = switch_light;
    cfg.backlight_ctx = &s_hw;
    cfg.transfer_pixels = 240;
    assert(xiaotai_display_ili9342c_create(&cfg, &d) == XIAOTAI_ERR_INVALID_ARG && d == &sentinel);
    cfg.backlight_pin = -1;
    assert(xiaotai_display_ili9342c_create(&cfg, &d) == XIAOTAI_OK && !s_hw.count);
    cfg.backlight_ctx = NULL;
    assert(d->desc.width == 240 && d->desc.height == 320 && !d->read_touch);
    assert(!(d->desc.flags & XIAOTAI_DISPLAY_DIMMABLE));
    for (unsigned i = 0; i < 100; ++i) {
        reset_hw();
        s_hw.fail_cmd = 0xb0;
        assert(d->open(d->self, NULL) == XIAOTAI_ERR_TIMEOUT);
        assert(s_hw.sent == 5 && find_event(EV_PANEL_DISP_ON) < 0);
        assert(find_event(EV_IO_DEL) > 0 && find_event(EV_SPI_FREE) > 0);
        assert(s_hw.events[0] == EV_LIGHT_OFF && s_hw.events[s_hw.count - 1] == EV_LIGHT_OFF);
    }
    reset_hw();
    xiaotai_display_handles_t handles;
    assert(d->open(d->self, &handles) == XIAOTAI_OK);
    assert(handles.panel && handles.panel_io && handles.swap_xy && handles.mirror_x);
    const uint8_t init[] = {0xc8,0xc0,0xc1,0xc5,0xb0,0xf6,0xe0,0xe1,0xb6,0x38,0x11,0x3a};
    assert(s_hw.sent == sizeof(init) && memcmp(s_hw.commands, init, sizeof(init)) == 0);
    assert(find_event(EV_PANEL_INIT) < 0 && find_event(EV_PANEL_RESET) < find_event(EV_WAIT));
    assert(s_hw.waits == 2 && find_event(EV_WAIT) < find_event(EV_CMD));
    assert(find_event(EV_PANEL_DISP_ON) > find_event(EV_PANEL_MIRROR) && find_event(EV_LIGHT_ON) < 0);
    assert(d->open(d->self, NULL) == XIAOTAI_OK && s_hw.sent == sizeof(init));
    uint16_t pixels[480] = {0};
    pixels[240] = 0xabcd;
    xiaotai_rect_t area = {.y = 318, .width = 240, .height = 2};
    assert(d->present(d->self, &area, pixels) == XIAOTAI_OK);
    assert(s_hw.draws == 2 && s_hw.last_y == 319 && !memcmp(s_hw.last_pixels, pixels + 240, 480));
    ++area.y;
    assert(d->present(d->self, &area, pixels) == XIAOTAI_ERR_INVALID_ARG && s_hw.draws == 2);
    assert(d->set_backlight(d->self, 100) == XIAOTAI_OK && find_event(EV_LIGHT_ON) > 0);
    bool reported = false;
    xiaotai_display_ili9342c_report(d, check_report, &reported);
    assert(reported);
    test_dma_lifetime(d, false);
    xiaotai_mem_free(s_hw.strip);
    free(d->self);

    reset_hw();
    cfg.cs_pin = -1;
    cfg.backlight_ctx = &s_hw;
    cfg.swap_xy = false;
    cfg.transfer_pixels = 320;
    assert(xiaotai_display_ili9342c_create(&cfg, &d) == XIAOTAI_OK);
    s_hw.fail_cmd = 0x3a;
    assert(d->open(d->self, NULL) == XIAOTAI_ERR_TIMEOUT);
    assert(find_event(EV_EXT_CS_ON) >= 0 && find_event(EV_EXT_CS_ON) < find_event(EV_PANEL_RESET));
    assert(find_event(EV_EXT_CS_OFF) > find_event(EV_CMD) && !s_hw.ext_cs_selected);
    assert(find_event(EV_PANEL_DISP_ON) < 0 && find_event(EV_LIGHT_ON) < 0);
    free(d->self);
}

int main(void)
{
    test_active_high_pwm_and_native_cs();
    test_board_switch();
    test_ili9342c();
    test_active_low_gpio_and_ext_cs_sequence();
    test_active_low_pwm_no_double_invert();
    test_ext_cs_failure_skips_panel_init();
    return 0;
}
