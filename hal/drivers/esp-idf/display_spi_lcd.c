// SPDX-License-Identifier: MIT
/* Single-lane panel, optional FT5x06 touch and independent board backlight. */
#include "panel_transfer.h"
#include "spi_lcd_internal.h"

#include <stdio.h>
#include <string.h>

#include "output_ops.h"
#include "i2c_bus_esp.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define TOUCH_DEFAULT_ADDRESS 0x38
#define TOUCH_TIMEOUT_MS 50
typedef enum { LCD_IDLE, LCD_STARTING, LCD_BINDING, LCD_CLOSING, LCD_RETAINED } lcd_phase_t;

typedef struct {
    xiaotai_display_t part;
    xiaotai_display_spi_lcd_config_t config;
    const char *name;
    uint32_t profile;
    xiaotai_spi_lcd_init_t init;
    bool open, backlight_ready, ext_cs_selected;
    lcd_phase_t phase;
    panel_transfer_t tx;
    void *touch;
    const xiaotai_gpio_ops_t *gpio;
    xiaotai_gpio_t *reset_pin, *light_pin;
    const xiaotai_pwm_config_ops_t *pwm;
    xiaotai_pwm_t *wave;
    uint32_t strip_pixels;
    uint8_t touch_chip, touch_vendor;
    xiaotai_err_t touch_error, backlight_error;
    uint32_t touch_errors;
} spi_lcd_t;

static xiaotai_err_t touch_read(spi_lcd_t *d, uint8_t reg, uint8_t *data, size_t size)
{
    return xiaotai_i2c_bus_esp_transmit_receive(d->config.touch_bus, d->touch, &reg, 1, data, size, TOUCH_TIMEOUT_MS);
}

static xiaotai_err_t open_touch(spi_lcd_t *d)
{
    const xiaotai_display_spi_lcd_config_t *c = &d->config;
    if (c->touch_reset_pin >= 0) {
        d->gpio = output_gpio();
        if (!d->gpio) return XIAOTAI_ERR_NOT_SUPPORTED;
        xiaotai_err_t err = d->gpio->open(c->touch_reset_pin, XIAOTAI_GPIO_OUTPUT, 0,
                                           OUTPUT_TIMEOUT_MS, &d->reset_pin);
        if (err) return err;
        xiaotai_delay_ms(10);
        err = d->gpio->write(d->reset_pin, 1, OUTPUT_TIMEOUT_MS);
        if (err) return err;
        xiaotai_delay_ms(200);
    }
    const uint8_t address = c->touch_address ? c->touch_address : TOUCH_DEFAULT_ADDRESS;
    xiaotai_err_t err = xiaotai_i2c_bus_esp_add_device(c->touch_bus, address, xiaotai_i2c_bus_hz(c->touch_bus), &d->touch);
    if (err != XIAOTAI_OK) return err;
    err = touch_read(d, 0xA3, &d->touch_chip, 1);              /* chip id */
    if (err == XIAOTAI_OK) err = touch_read(d, 0xA8, &d->touch_vendor, 1);  /* vendor id */
    return err;
}

static bool release_touch(spi_lcd_t *d)
{
    bool released = true;
    if (d->reset_pin) {
        released = d->gpio->close(d->reset_pin) == XIAOTAI_OK;
        if (released) d->reset_pin = NULL;
    }
    if (!d->touch) return released;
    /* The bus owns retirement even on failure. Never try this handle twice. */
    const xiaotai_err_t err = xiaotai_i2c_bus_esp_rm_device(d->config.touch_bus, d->touch);
    d->touch = NULL;
    if (err != XIAOTAI_OK) XIAOTAI_LOGE("display", "%s touch rollback failed: 0x%x", d->name, (unsigned)err);
    return released && err == XIAOTAI_OK;
}

xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected);
/* Optional board hook for panels whose chip-select sits on an I/O expander
 * (cs_pin < 0). Select only once the bus is ready, deselect on rollback. */
__attribute__((weak)) xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected)
{
    (void)selected;
    return XIAOTAI_OK;
}

/* Only a released binder can roll back a new start. Retry DMA and panel
 * teardown, but never forget a failed touch retirement or backlight close. */
static lcd_phase_t rollback(spi_lcd_t *d, bool touch_clean)
{
    if (panel_drain(&d->tx)) return touch_clean ? LCD_CLOSING : LCD_RETAINED;
    touch_clean = touch_clean && release_touch(d);
    const lcd_phase_t pending = touch_clean ? LCD_CLOSING : LCD_RETAINED;
    if (d->ext_cs_selected) {
        if (xiaotai_board_spi_lcd_select(false) != XIAOTAI_OK) return pending;
        d->ext_cs_selected = false;
    }
    if (panel_release(&d->tx)) return pending;
    xiaotai_err_t light = XIAOTAI_OK;
    if (d->config.backlight) {
        /* Also retry an initial OFF that failed with an unknown rail state. */
        light = d->config.backlight(d->config.backlight_ctx, false);
    } else if (d->backlight_ready) {
        const uint32_t off_level = d->config.backlight_active_low ? 1u : 0u;
        if (d->light_pin) {
            /* GPIO close resets the pin. Hold OFF across panel retries. */
            light = d->gpio->write(d->light_pin, off_level, OUTPUT_TIMEOUT_MS);
        } else if (d->wave) {
            light = d->pwm->close_at(d->wave, off_level);
            if (light) light = d->pwm->close_at(d->wave, off_level);
            if (!light) d->wave = NULL;
        }
    }
    if (light != XIAOTAI_OK) XIAOTAI_LOGW("display", "%s backlight off failed: 0x%x", d->name, (unsigned)light);
    /* A switch that never came up has no acquired resource to release. */
    if (d->backlight_ready && light != XIAOTAI_OK) return LCD_RETAINED;
    d->backlight_ready = false;
    return touch_clean ? LCD_IDLE : LCD_RETAINED;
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
    xiaotai_err_t err;
    if (!c->backlight_hz) {
        d->gpio = output_gpio();
        if (!d->gpio) return XIAOTAI_ERR_NOT_SUPPORTED;
        if (d->light_pin) {
            err = d->gpio->write(d->light_pin, c->backlight_active_low, OUTPUT_TIMEOUT_MS);
        } else {
            err = d->gpio->open(c->backlight_pin, XIAOTAI_GPIO_OUTPUT, c->backlight_active_low,
                                OUTPUT_TIMEOUT_MS, &d->light_pin);
        }
    } else {
        if (c->backlight_timer < 0 || c->backlight_channel < 0) return XIAOTAI_ERR_INVALID_ARG;
        d->pwm = output_pwm(c->backlight_hz);
        if (!d->pwm) return XIAOTAI_ERR_NOT_SUPPORTED;
        const xiaotai_pwm_config_t route = {
            .active_low = c->backlight_active_low, .explicit_route = 1, .timer = c->backlight_timer,
            .channel = c->backlight_channel, .resolution_bits = 10,
        };
        err = d->pwm->open_config(c->backlight_pin, &route, &d->wave);
    }
    d->backlight_ready = err == XIAOTAI_OK;
    return err;
}

static xiaotai_err_t open_panel(spi_lcd_t *d)
{
    const xiaotai_display_spi_lcd_config_t *c = &d->config;
    const xiaotai_spi_panel_config_t cfg = {
        .struct_size = sizeof(cfg), .profile = d->profile, .controller = c->spi_host,
        .mode = c->spi_mode, .hz = c->hz, .sclk = c->sclk_pin, .cs = c->cs_pin, .dc = c->dc_pin,
        .data = {c->mosi_pin, UINT32_MAX, UINT32_MAX, UINT32_MAX}, .reset = c->reset_pin,
        .width = c->native_width, .height = c->native_height, .max_bytes = c->transfer_pixels * 2u,
        .flags = (c->bgr ? XIAOTAI_SPI_PANEL_BGR : 0) | (c->invert ? XIAOTAI_SPI_PANEL_INVERT : 0) |
                 (c->swap_xy ? XIAOTAI_SPI_PANEL_SWAP_XY : 0) | (c->mirror_x ? XIAOTAI_SPI_PANEL_MIRROR_X : 0) |
                 (c->mirror_y ? XIAOTAI_SPI_PANEL_MIRROR_Y : 0),
    };
    panel_transfer_t *t = &d->tx;
    int err = t->ops->open_panel(&cfg, &t->handle, &t->alignment);
    /* Mode 2 needs clocks, not just a bus acquire, to settle SCLK high.
     * The ST7789 ignores this first SWRESET while CS is high. */
    const bool warmup = d->profile == XIAOTAI_SPI_PANEL_ST7789 && c->spi_mode == 2 &&
                        c->cs_pin < 0 && c->reset_pin < 0;
    if (!err && (c->reset_pin >= 0 || warmup)) err = panel_control(t, XIAOTAI_SPI_PANEL_RESET, 0);
    if (!err && c->cs_pin < 0) {
        err = xiaotai_board_spi_lcd_select(true);
        d->ext_cs_selected = !err;
    }
    /* Reset even a panel that stayed powered across reboot. Allow the full
     * SWRESET-to-SLPOUT interval before init, independent of the port delay. */
    if (!err && c->reset_pin < 0) err = panel_control(t, XIAOTAI_SPI_PANEL_RESET, 0);
    if (!err && warmup) xiaotai_delay_ms(120);
    if (!err) err = d->init ? d->init(t->ops, t->handle) : t->ops->init(t->handle, NULL, 0, PANEL_TIMEOUT_MS);
    if (!err) err = panel_control(t, XIAOTAI_SPI_PANEL_DISPLAY, 1);
    return err;
}

static xiaotai_err_t start_display(spi_lcd_t *d, xiaotai_display_handles_t *out,
                                   xiaotai_display_bind_fn bind, void *ctx)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->phase == LCD_CLOSING) {
        d->phase = LCD_STARTING; /* Block reentry through board hooks during cleanup. */
        d->phase = rollback(d, true);
    }
    if (d->phase != LCD_IDLE) return XIAOTAI_ERR_BUSY;
    if (d->open && !bind && d->touch_error != XIAOTAI_OK) return d->touch_error;
    if (panel_drain(&d->tx)) return XIAOTAI_ERR_TIMEOUT;

    d->phase = LCD_STARTING;
    xiaotai_err_t err = XIAOTAI_OK;
    bool released = true;
    bool touch_clean = true;
    if (!d->open) {
        err = panel_discover(&d->tx);
        if (err) {
            d->phase = LCD_IDLE;
            return err;
        }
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

    xiaotai_display_handles_t handles = {
        .touch_error = d->touch_error,
        .swap_xy = d->config.swap_xy, .mirror_x = d->config.mirror_x, .mirror_y = d->config.mirror_y,
    };
    if (bind || out) {
        err = d->tx.ops->binding(d->tx.handle, &handles.panel, &handles.panel_io);
        if (err) goto failed;
    }
    if (bind) {
        d->phase = LCD_BINDING;
        released = false;
        err = bind(ctx, &handles, &released);
        d->phase = LCD_STARTING;
        if (err == XIAOTAI_OK && panel_drain(&d->tx)) err = XIAOTAI_ERR_TIMEOUT;
        if (err != XIAOTAI_OK) goto failed;
    }
    d->open = true;
    d->phase = LCD_IDLE;
    if (out) *out = handles;
    return XIAOTAI_OK;

failed:
    /* A borrowed display is never ours to tear down. A new one must stay
     * quarantined if native callbacks or the private strip may still be live. */
    if (d->open) d->phase = LCD_IDLE;
    else d->phase = released ? rollback(d, touch_clean) : LCD_RETAINED;
    if (d->phase != LCD_IDLE) {
        XIAOTAI_LOGE("display", "%s startup failed (0x%x), rollback incomplete", d->name, (unsigned)err);
        return bind ? err : XIAOTAI_ERR_INVALID_STATE;
    }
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
        return d->gpio->write(d->light_pin, level, OUTPUT_TIMEOUT_MS);
    }
    uint32_t hz, ppm;
    return d->pwm->base.set(d->wave, c->backlight_hz, percent * 10000u, &hz, &ppm);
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
    if (panel_drain(&d->tx)) return XIAOTAI_ERR_TIMEOUT;
    /* Renderers that use only the native handles need no staging memory. */
    int err = panel_allocate(&d->tx, d->strip_pixels);
    if (err) return err;
    const uint8_t *source = pixels;
    for (uint32_t y = 0; y < area->height; y += rows) {
        const uint32_t remaining = (uint32_t)(area->height - y);
        const uint16_t n = (uint16_t)(remaining < rows ? remaining : rows);
        memcpy(d->tx.strip, source + (size_t)y * area->width * 2u, (size_t)n * area->width * 2u);
        err = panel_send(&d->tx, area->x, area->y + y, area->width, n);
        if (err) return err;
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
    /* A bad contact is a failed sample, not a screen edge or a lift. */
    if (x >= c->native_width || y >= c->native_height) {
        ++d->touch_errors;
        return XIAOTAI_ERR_INVALID_RESPONSE;
    }
    if (c->touch_mirror_x) x = (uint16_t)(c->native_width - 1u - x);
    if (c->touch_mirror_y) y = (uint16_t)(c->native_height - 1u - y);
    points[0] = c->touch_swap_xy ? (xiaotai_touch_point_t){.x = y, .y = x} : (xiaotai_touch_point_t){.x = x, .y = y};
    *count = 1;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_display_spi_lcd_create(const xiaotai_display_spi_lcd_config_t *config, const char *name,
                                             uint32_t profile, xiaotai_spi_lcd_init_t init,
                                             const xiaotai_display_t **out)
{
    if (!config || !name || !out || config->spi_mode > 3 || !config->native_width || !config->native_height || !config->hz ||
        (config->backlight && config->backlight_pin >= 0) ||
        config->transfer_pixels < (config->swap_xy ? config->native_height : config->native_width))
        return XIAOTAI_ERR_INVALID_ARG;
    if (config->transfer_pixels > UINT32_MAX / 2u) return XIAOTAI_ERR_INVALID_SIZE;
    spi_lcd_t *d = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*d));
    if (!d) return XIAOTAI_ERR_NO_MEM;
    d->config = *config;
    d->name = name;
    d->profile = profile;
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
             d->open ? "open" : "closed", (unsigned)d->tx.transfers, (unsigned)d->tx.timeouts);
    write(ctx, line);
    if (!d->config.touch_bus) return;
    snprintf(line, sizeof(line), "touch ft5x06 at 0x%02x: chip 0x%02x vendor 0x%02x, open 0x%x, %u read errors",
             (unsigned)(d->config.touch_address ? d->config.touch_address : TOUCH_DEFAULT_ADDRESS),
             (unsigned)d->touch_chip, (unsigned)d->touch_vendor, (unsigned)d->touch_error, (unsigned)d->touch_errors);
    write(ctx, line);
}
