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
#include "i2c_bus_esp.h"
#include "xiaotai/port/mem.h"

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
    (void)kind;
    return calloc(count, size);
}

void xiaotai_mem_free(void *ptr) { free(ptr); }
uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *bus) { (void)bus; return 100000u; }
void *xiaotai_i2c_bus_native(xiaotai_i2c_bus_t *bus) { return bus; }

void vTaskDelay(unsigned ticks) { (void)ticks; }
SemaphoreHandle_t xSemaphoreCreateBinary(void) { return (SemaphoreHandle_t)(uintptr_t)0x1001u; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, unsigned ticks) { (void)sem; (void)ticks; return pdTRUE; }
BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t sem, BaseType_t *woken)
{
    (void)sem;
    if (woken) *woken = pdFALSE;
    return pdTRUE;
}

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
    (void)config;
    *out = (esp_lcd_panel_io_handle_t)(uintptr_t)0x2001u;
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
    (void)y0;
    (void)x1;
    (void)y1;
    (void)color;
    return ESP_OK;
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
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7789", fake_new_panel, &disp) == XIAOTAI_OK);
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
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7789", fake_new_panel, &disp) == XIAOTAI_OK);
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
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7789", fake_new_panel, &disp) == XIAOTAI_OK);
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
    cfg.backlight_pin = 28;
    cfg.backlight_active_low = false;
    cfg.backlight_hz = 5000u;
    cfg.backlight_timer = 1;
    cfg.backlight_channel = 1;
    const xiaotai_display_t *disp = NULL;
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7796", fake_new_panel, &disp) == XIAOTAI_OK);
    assert((disp->desc.flags & XIAOTAI_DISPLAY_DIMMABLE) != 0u);

    assert(disp->open(disp->self, NULL) == XIAOTAI_OK);
    assert(s_hw.ext_cs_calls == 0);
    assert(s_hw.last_ledc_ch.flags.output_invert == 0u);
    assert(s_hw.last_ledc_ch.duty == 0u);

    assert(disp->set_backlight(disp->self, 100u) == XIAOTAI_OK);
    assert(s_hw.last_duty == 1024u);
    assert(disp->set_backlight(disp->self, 50u) == XIAOTAI_OK);
    assert(s_hw.last_duty == 512u);
    assert(disp->set_backlight(disp->self, 0u) == XIAOTAI_OK);
    assert(s_hw.last_duty == 0u);
    free(disp->self);

    /* Rollback on active-high PWM must stop at physical LOW (idle_level = 0) and never touch external CS. */
    reset_hw();
    s_hw.fail_panel_init = true;
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7796", fake_new_panel, &disp) == XIAOTAI_OK);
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
    assert(xiaotai_display_spi_lcd_create(&cfg, "st7789", fake_new_panel, &disp) == XIAOTAI_OK);
    assert(disp->open(disp->self, NULL) == XIAOTAI_FAIL);
    assert(find_event(EV_PANEL_INIT) < 0);
    assert(find_event(EV_EXT_CS_OFF) < 0);
    assert(s_hw.gpio_level == 1u);
    free(disp->self);
}

int main(void)
{
    test_active_low_gpio_and_ext_cs_sequence();
    test_active_low_pwm_no_double_invert();
    test_active_high_pwm_and_native_cs();
    test_ext_cs_failure_skips_panel_init();
    return 0;
}
