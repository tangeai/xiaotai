// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/display_spi_lcd.h, the part behind the ST7796,
 * ST7789 and ILI9342C drivers (display_spi_lcd_esp.h). The panel goes through esp_lcd's SPI
 * panel IO and the controller's esp_lcd driver the caller names (its own
 * power-on sequence); the touch controller is read directly over I2C (FT5x06 register
 * map: 0x02 number of points, then 6 bytes a point); the backlight is an
 * GPIO, LEDC PWM channel or board switch. DMA reads only a private strip,
 * so even on timeout the caller may reuse its buffer. */
#include "display_spi_lcd_esp.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "i2c_bus_esp.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"

#define TOUCH_DEFAULT_ADDRESS 0x38
#define TOUCH_TIMEOUT_MS 50
#define TRANSFER_TIMEOUT_MS 1000
#define STRIP_PIXELS 2048u  /* 4 KiB, or one row if wider */
#define BACKLIGHT_BITS LEDC_TIMER_10_BIT
#define BACKLIGHT_FULL (1u << 10)

typedef struct {
    xiaotai_display_t part;
    xiaotai_display_spi_lcd_config_t config;
    const char *name;
    xiaotai_spi_lcd_new_panel_t new_panel;
    xiaotai_spi_lcd_init_t init;
    bool open, bus_ready, backlight_ready, ext_cs_selected;
    enum { LCD_IDLE, LCD_STARTING, LCD_BINDING, LCD_RETAINED } phase;
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_handle_t panel;
    i2c_master_dev_handle_t touch;
    SemaphoreHandle_t done;
    uint8_t *strip;
    uint32_t strip_pixels;
    bool pending;
    uint8_t touch_chip, touch_vendor;
    xiaotai_err_t touch_error, backlight_error;
    uint32_t transfers, timeouts, touch_errors;
} spi_lcd_t;

static xiaotai_err_t from_esp(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return XIAOTAI_OK;
    case ESP_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_ERR_INVALID_ARG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_ERR_INVALID_STATE: return XIAOTAI_ERR_INVALID_STATE;
    case ESP_ERR_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    case ESP_ERR_NOT_FOUND: return XIAOTAI_ERR_NOT_FOUND;
    default: return XIAOTAI_FAIL;
    }
}

static bool on_transfer_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *ctx)
{
    (void)io; (void)event;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(((spi_lcd_t *)ctx)->done, &woken);
    return woken == pdTRUE;
}

/* Serialized engine, one outstanding draw. A timeout leaves its completion
 * owed; never hand out the IO or submit another strip until it arrives. */
static bool idle(spi_lcd_t *d)
{
    if (d->pending && xSemaphoreTake(d->done, 0) != pdTRUE) return false;
    d->pending = false;
    return true;
}

static xiaotai_err_t touch_read(spi_lcd_t *d, uint8_t reg, uint8_t *data, size_t size)
{
    return xiaotai_i2c_bus_esp_transmit_receive(d->config.touch_bus, d->touch, &reg, 1, data, size, TOUCH_TIMEOUT_MS);
}

static xiaotai_err_t open_touch(spi_lcd_t *d)
{
    const xiaotai_display_spi_lcd_config_t *c = &d->config;
    if (c->touch_reset_pin >= 0) {
        const gpio_config_t pin = {.pin_bit_mask = 1ull << c->touch_reset_pin, .mode = GPIO_MODE_OUTPUT};
        esp_err_t err = gpio_config(&pin);
        if (err == ESP_OK) err = gpio_set_level(c->touch_reset_pin, 0);
        if (err != ESP_OK) return from_esp(err);
        vTaskDelay(pdMS_TO_TICKS(10));
        err = gpio_set_level(c->touch_reset_pin, 1);
        if (err != ESP_OK) return from_esp(err);
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    const uint8_t address = c->touch_address ? c->touch_address : TOUCH_DEFAULT_ADDRESS;
    void *dev = NULL;
    xiaotai_err_t err = xiaotai_i2c_bus_esp_add_device(c->touch_bus, address, xiaotai_i2c_bus_hz(c->touch_bus), &dev);
    if (err != XIAOTAI_OK) return err;
    d->touch = (i2c_master_dev_handle_t)dev;
    err = touch_read(d, 0xA3, &d->touch_chip, 1);              /* chip id */
    if (err == XIAOTAI_OK) err = touch_read(d, 0xA8, &d->touch_vendor, 1);  /* vendor id */
    return err;
}

static bool release_touch(spi_lcd_t *d)
{
    if (!d->touch) return true;
    /* The bus owns retirement even on failure. Never try this handle twice. */
    const xiaotai_err_t err = xiaotai_i2c_bus_esp_rm_device(d->config.touch_bus, d->touch);
    d->touch = NULL;
    if (err != XIAOTAI_OK) XIAOTAI_LOGE("display", "%s touch rollback failed: 0x%x", d->name, (unsigned)err);
    return err == XIAOTAI_OK;
}

xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected);
/* Optional board hook for panels whose chip-select sits on an I/O expander
 * (cs_pin < 0): asserted after SPI bus + panel_reset establish the bus idle
 * clock polarity (e.g. SPI Mode 2 CPOL=1) and deasserted on rollback. */
__attribute__((weak)) xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected)
{
    (void)selected;
    return XIAOTAI_OK;
}

static uint32_t backlight_pwm_duty(uint8_t percent, bool active_low)
{
    const uint32_t on_duty = (BACKLIGHT_FULL * percent + 50u) / 100u;
    return active_low ? (BACKLIGHT_FULL - on_duty) : on_duty;
}

/* Called only for a new start with no binder or DMA access outstanding. */
static bool close_all(spi_lcd_t *d)
{
    const bool touch_clean = release_touch(d);
    if (d->panel && esp_lcd_panel_del(d->panel) != ESP_OK) return false;
    d->panel = NULL;
    if (d->io && esp_lcd_panel_io_del(d->io) != ESP_OK) return false;
    d->io = NULL;
    xiaotai_mem_free(d->strip);
    d->strip = NULL;
    if (d->ext_cs_selected) {
        if (xiaotai_board_spi_lcd_select(false) != XIAOTAI_OK) return false;
        d->ext_cs_selected = false;
    }
    if (d->bus_ready && spi_bus_free(d->config.spi_host) != ESP_OK) return false;
    d->bus_ready = false;
    xiaotai_err_t light = XIAOTAI_OK;
    if (d->config.backlight) {
        /* Also retry an initial OFF that failed with an unknown rail state. */
        light = d->config.backlight(d->config.backlight_ctx, false);
    } else if (d->backlight_ready) {
        const uint32_t off_level = d->config.backlight_active_low ? 1u : 0u;
        if (d->config.backlight_hz == 0u) {
            light = from_esp(gpio_set_level(d->config.backlight_pin, off_level));
        } else {
            light = from_esp(ledc_stop(LEDC_LOW_SPEED_MODE, d->config.backlight_channel, off_level));
        }
    }
    if (light != XIAOTAI_OK) XIAOTAI_LOGW("display", "%s backlight off failed: 0x%x", d->name, (unsigned)light);
    /* A switch that never came up has no acquired resource to release. */
    const bool light_clean = !d->backlight_ready || light == XIAOTAI_OK;
    d->backlight_ready = false;
    return touch_clean && light_clean;
}

static xiaotai_err_t open_backlight(spi_lcd_t *d)
{
    const xiaotai_display_spi_lcd_config_t *c = &d->config;
    if (c->backlight) {
        const xiaotai_err_t err = c->backlight(c->backlight_ctx, false);
        d->backlight_ready = err == XIAOTAI_OK;
        return err;
    }
    if (c->backlight_pin < 0) return XIAOTAI_OK;
    if (c->backlight_hz == 0u) {
        const uint32_t off_level = c->backlight_active_low ? 1u : 0u;
        const gpio_config_t pin = {.pin_bit_mask = 1ull << c->backlight_pin, .mode = GPIO_MODE_OUTPUT};
        esp_err_t err = gpio_set_level(c->backlight_pin, off_level);
        if (err == ESP_OK) err = gpio_config(&pin);
        if (err == ESP_OK) err = gpio_set_level(c->backlight_pin, off_level);
        d->backlight_ready = err == ESP_OK;
        return from_esp(err);
    }
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = BACKLIGHT_BITS, .timer_num = c->backlight_timer,
        .freq_hz = c->backlight_hz, .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t channel = {
        .gpio_num = c->backlight_pin, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = c->backlight_channel,
        .timer_sel = c->backlight_timer, .duty = backlight_pwm_duty(0u, c->backlight_active_low),
        .flags.output_invert = 0,
    };
    esp_err_t err = ledc_timer_config(&timer);
    if (err == ESP_OK) err = ledc_channel_config(&channel);
    d->backlight_ready = err == ESP_OK;
    return from_esp(err);
}

static xiaotai_err_t open_panel(spi_lcd_t *d)
{
    const xiaotai_display_spi_lcd_config_t *c = &d->config;
    const bool reset_after_select = d->init && c->cs_pin < 0 && c->reset_pin < 0;
    const spi_bus_config_t bus = {
        .sclk_io_num = c->sclk_pin, .mosi_io_num = c->mosi_pin, .miso_io_num = -1,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = (int)(c->transfer_pixels * 2),
    };
    esp_err_t err = spi_bus_initialize(c->spi_host, &bus, SPI_DMA_CH_AUTO);
    d->bus_ready = err == ESP_OK;
    if (err == ESP_OK) {
        const esp_lcd_panel_io_spi_config_t io = {
            .cs_gpio_num = c->cs_pin, .dc_gpio_num = c->dc_pin, .spi_mode = c->spi_mode, .pclk_hz = c->hz,
            .trans_queue_depth = 10, .on_color_trans_done = on_transfer_done, .user_ctx = d,
            .lcd_cmd_bits = 8, .lcd_param_bits = 8,
        };
        err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)c->spi_host, &io, &d->io);
    }
    if (err == ESP_OK) {
        const esp_lcd_panel_dev_config_t dev = {
            .reset_gpio_num = c->reset_pin,
            .rgb_ele_order = c->bgr ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
            .bits_per_pixel = 16,
        };
        err = d->new_panel(d->io, &dev, &d->panel);
    }
    /* A software reset needs CS asserted before its command. */
    if (err == ESP_OK && !reset_after_select) err = esp_lcd_panel_reset(d->panel);
    if (err != ESP_OK) return from_esp(err);
    if (c->cs_pin < 0) {
        const xiaotai_err_t result = xiaotai_board_spi_lcd_select(true);
        if (result != XIAOTAI_OK) return result;
        d->ext_cs_selected = true;
    }
    if (reset_after_select) err = esp_lcd_panel_reset(d->panel);
    if (err == ESP_OK) err = d->init ? d->init(d->io) : esp_lcd_panel_init(d->panel);
    if (err == ESP_OK) err = esp_lcd_panel_invert_color(d->panel, c->invert);
    if (err == ESP_OK) err = esp_lcd_panel_swap_xy(d->panel, c->swap_xy);
    if (err == ESP_OK) err = esp_lcd_panel_mirror(d->panel, c->mirror_x, c->mirror_y);
    if (err == ESP_OK) err = esp_lcd_panel_disp_on_off(d->panel, true);
    return from_esp(err);
}

static xiaotai_err_t start_display(spi_lcd_t *d, xiaotai_display_handles_t *out,
                                   xiaotai_display_bind_fn bind, void *ctx)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->phase != LCD_IDLE) return XIAOTAI_ERR_BUSY;
    if (d->open && !bind && d->touch_error != XIAOTAI_OK) return d->touch_error;
    if (!idle(d)) return XIAOTAI_ERR_TIMEOUT;

    d->phase = LCD_STARTING;
    xiaotai_err_t err = XIAOTAI_OK;
    bool released = true;
    bool touch_clean = true;
    if (!d->open) {
        d->backlight_error = open_backlight(d);
        if (d->backlight_error != XIAOTAI_OK)
            XIAOTAI_LOGW("display", "%s initial backlight off failed: 0x%x", d->name, (unsigned)d->backlight_error);
        err = open_panel(d);
        if (err != XIAOTAI_OK) goto failed;
        if (d->config.touch_bus) {
            d->touch_error = open_touch(d);
            if (d->touch_error != XIAOTAI_OK) {
                touch_clean = release_touch(d);
                if (!bind || !touch_clean) {
                    err = d->touch_error;
                    goto failed;
                }
            }
        }
    }

    const xiaotai_display_handles_t handles = {
        .panel = d->panel, .panel_io = d->io, .touch_error = d->touch_error,
        .swap_xy = d->config.swap_xy, .mirror_x = d->config.mirror_x, .mirror_y = d->config.mirror_y,
    };
    if (bind) {
        d->phase = LCD_BINDING;
        released = false;
        err = bind(ctx, &handles, &released);
        d->phase = LCD_STARTING;
        if (err == XIAOTAI_OK && !idle(d)) err = XIAOTAI_ERR_TIMEOUT;
        if (err != XIAOTAI_OK) goto failed;
    }
    d->open = true;
    d->phase = LCD_IDLE;
    if (out) *out = handles;
    return XIAOTAI_OK;

failed:
    /* A borrowed display is never ours to tear down. A new one must stay
     * quarantined if native callbacks or the private strip may still be live. */
    if (!d->open && (!released || !idle(d) || !close_all(d) || !touch_clean)) {
        d->phase = LCD_RETAINED;
        XIAOTAI_LOGE("display", "%s startup failed (0x%x), rollback incomplete", d->name, (unsigned)err);
        return bind ? err : XIAOTAI_ERR_INVALID_STATE;
    }
    d->phase = LCD_IDLE;
    return err;
}

static xiaotai_err_t display_open(void *self, xiaotai_display_handles_t *handles)
{
    return start_display(self, handles, NULL, NULL);
}

static xiaotai_err_t display_open_bound(void *self, xiaotai_display_bind_fn bind, void *ctx)
{
    if (!bind) return XIAOTAI_ERR_INVALID_ARG;
    return start_display(self, NULL, bind, ctx);
}

static xiaotai_err_t display_set_backlight(void *self, uint8_t percent)
{
    spi_lcd_t *d = self;
    if (!d->open) return XIAOTAI_ERR_INVALID_STATE;
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (!d->backlight_ready) return d->backlight_error;
    const xiaotai_display_spi_lcd_config_t *c = &d->config;
    if (c->backlight) return c->backlight(c->backlight_ctx, percent != 0u);
    if (c->backlight_hz == 0u) {
        const uint32_t level = ((percent > 0u) != c->backlight_active_low) ? 1u : 0u;
        return from_esp(gpio_set_level(c->backlight_pin, level));
    }
    const uint32_t duty = backlight_pwm_duty(percent, c->backlight_active_low);
    esp_err_t err = ledc_set_duty(LEDC_LOW_SPEED_MODE, c->backlight_channel, duty);
    if (err == ESP_OK) err = ledc_update_duty(LEDC_LOW_SPEED_MODE, c->backlight_channel);
    return from_esp(err);
}

static xiaotai_err_t display_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    spi_lcd_t *d = self;
    if (!d->open && d->phase != LCD_BINDING) return XIAOTAI_ERR_INVALID_STATE;
    if (!area || !pixels || !area->width || !area->height) return XIAOTAI_ERR_INVALID_ARG;
    const uint16_t width = d->part.desc.width, height = d->part.desc.height;
    if ((uint32_t)area->x + area->width > width || (uint32_t)area->y + area->height > height)
        return XIAOTAI_ERR_INVALID_ARG;
    const uint32_t rows = d->strip_pixels / area->width;
    if (!rows) return XIAOTAI_ERR_INVALID_ARG;
    if (!idle(d)) return XIAOTAI_ERR_TIMEOUT;
    /* Renderers that use only the native handles need no staging memory. */
    if (!d->strip) {
        d->strip = xiaotai_mem_calloc(XIAOTAI_MEM_DMA, d->strip_pixels, 2u);
        if (!d->strip) return XIAOTAI_ERR_NO_MEM;
    }
    const uint8_t *source = pixels;
    for (uint32_t y = 0; y < area->height; y += rows) {
        const uint32_t remaining = (uint32_t)(area->height - y);
        const uint16_t n = (uint16_t)(remaining < rows ? remaining : rows);
        memcpy(d->strip, source + (size_t)y * area->width * 2u, (size_t)n * area->width * 2u);
        const esp_err_t err = esp_lcd_panel_draw_bitmap(d->panel, area->x, area->y + y, area->x + area->width,
                                                       area->y + y + n, d->strip);
        if (err != ESP_OK) return from_esp(err);
        ++d->transfers;
        if (xSemaphoreTake(d->done, pdMS_TO_TICKS(TRANSFER_TIMEOUT_MS)) != pdTRUE) {
            d->pending = true;
            ++d->timeouts;
            return XIAOTAI_ERR_TIMEOUT;
        }
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t display_read_touch(void *self, xiaotai_touch_point_t *points, size_t capacity, size_t *count)
{
    spi_lcd_t *d = self;
    if (!count) return XIAOTAI_ERR_INVALID_ARG;
    *count = 0;
    if (!d->open || !d->touch) return XIAOTAI_ERR_INVALID_STATE;
    uint8_t raw[1 + 6];  /* number of points, then the first point */
    const xiaotai_err_t err = touch_read(d, 0x02, raw, sizeof(raw));
    if (err != XIAOTAI_OK) {
        ++d->touch_errors;
        return err;
    }
    const uint8_t touched = raw[0] & 0x0f;
    if (!touched || touched > 5 || !capacity || !points) return XIAOTAI_OK;
    const xiaotai_display_spi_lcd_config_t *c = &d->config;
    uint16_t x = (uint16_t)(((raw[1] & 0x0f) << 8) | raw[2]);
    uint16_t y = (uint16_t)(((raw[3] & 0x0f) << 8) | raw[4]);
    if (c->touch_mirror_x) x = (uint16_t)(c->native_width - 1u - (x < c->native_width ? x : c->native_width - 1u));
    if (c->touch_mirror_y) y = (uint16_t)(c->native_height - 1u - (y < c->native_height ? y : c->native_height - 1u));
    points[0] = c->touch_swap_xy ? (xiaotai_touch_point_t){.x = y, .y = x} : (xiaotai_touch_point_t){.x = x, .y = y};
    *count = 1;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_display_spi_lcd_create(const xiaotai_display_spi_lcd_config_t *config, const char *name,
                                             xiaotai_spi_lcd_new_panel_t new_panel, xiaotai_spi_lcd_init_t init,
                                             const xiaotai_display_t **out)
{
    if (!config || !name || !new_panel || !out || config->spi_mode > 3 || !config->native_width || !config->native_height || !config->hz ||
        (config->backlight && config->backlight_pin >= 0) ||
        config->transfer_pixels < (config->swap_xy ? config->native_height : config->native_width))
        return XIAOTAI_ERR_INVALID_ARG;
    spi_lcd_t *d = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*d));
    if (!d) return XIAOTAI_ERR_NO_MEM;
    d->done = xSemaphoreCreateBinary();
    if (!d->done) {
        xiaotai_mem_free(d);
        return XIAOTAI_ERR_NO_MEM;
    }
    d->config = *config;
    d->name = name;
    d->new_panel = new_panel;
    d->init = init;
    d->part.desc = (xiaotai_display_desc_t){
        .width = config->swap_xy ? config->native_height : config->native_width,
        .height = config->swap_xy ? config->native_width : config->native_height,
        .pixel = XIAOTAI_PIXEL_RGB565, .touch = config->touch_bus != NULL, .render = XIAOTAI_RENDER_PARTIAL,
        .transfer_pixels = config->transfer_pixels,
        .flags = XIAOTAI_DISPLAY_SWAP_BYTES |
                 (config->backlight_pin >= 0 && config->backlight_hz > 0u ? XIAOTAI_DISPLAY_DIMMABLE : 0u),
    };
    d->strip_pixels = config->transfer_pixels < STRIP_PIXELS ? config->transfer_pixels : STRIP_PIXELS;
    if (d->strip_pixels < d->part.desc.width) d->strip_pixels = d->part.desc.width;
    d->part.open = display_open;
    d->part.open_bound = display_open_bound;
    d->part.set_backlight = display_set_backlight;
    d->part.present = display_present;
    d->part.read_touch = config->touch_bus ? display_read_touch : NULL;
    d->part.self = d;
    *out = &d->part;
    return XIAOTAI_OK;
}

void xiaotai_display_spi_lcd_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!display || !write) return;
    const spi_lcd_t *d = display->self;
    char line[160];
    snprintf(line, sizeof(line), "display %s %ux%u spi %u MHz: %s, %u transfers, %u timeouts", d->name,
             (unsigned)display->desc.width, (unsigned)display->desc.height, (unsigned)(d->config.hz / 1000000u),
             d->open ? "open" : "closed", (unsigned)d->transfers, (unsigned)d->timeouts);
    write(ctx, line);
    if (!d->config.touch_bus) return;
    snprintf(line, sizeof(line), "touch ft5x06 at 0x%02x: chip 0x%02x vendor 0x%02x, open 0x%x, %u read errors",
             (unsigned)(d->config.touch_address ? d->config.touch_address : TOUCH_DEFAULT_ADDRESS),
             (unsigned)d->touch_chip, (unsigned)d->touch_vendor, (unsigned)d->touch_error, (unsigned)d->touch_errors);
    write(ctx, line);
}
