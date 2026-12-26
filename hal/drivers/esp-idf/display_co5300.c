// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/display_co5300.h. The panel goes through esp_lcd's
 * SPI panel IO in quad mode and Espressif's CO5300 controller driver (which
 * frames each command for quad SPI); the touch controller is read directly
 * over I2C (CST92xx: report at 0xD000, acknowledged by writing 0xAB back;
 * CST820: report at 0x02, not acknowledged).
 * DMA reads only a private strip, including the initial black clear. */
#include "xiaotai/drivers/display_co5300.h"

#include <stdio.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "i2c_bus_esp.h"
#include "xiaotai/port/mem.h"

#define TOUCH_DEFAULT_ADDRESS 0x5a
#define TOUCH_TIMEOUT_MS 50
#define TOUCH_REPORT 0xD000u
#define TOUCH_MARKER 0xABu
#define TOUCH_PRESSED 0x06u   /* low nibble of a point's first byte, bit 0 ignored */
#define CST820_ADDRESS 0x15
#define CST820_REPORT 0x02u   /* finger count, X high, X low, Y high, Y low */
#define CST820_AUTO_SLEEP 0xfeu  /* non-zero: no automatic standby */
#define TRANSFER_TIMEOUT_MS 1000
#define STRIP_PIXELS 2048u  /* 4 KiB, or two rows if wider */

typedef struct {
    xiaotai_display_t part;
    xiaotai_display_co5300_config_t config;
    co5300_lcd_init_cmd_t *init;           /* the board's sequence in the controller driver's form */
    bool open, binding, retained, bus_ready, dark;
    uint16_t rows;                         /* rows per transfer, even */
    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_handle_t panel;
    i2c_master_dev_handle_t touch;
    SemaphoreHandle_t done;
    uint8_t *strip;
    bool pending;
    xiaotai_err_t touch_error;
    uint32_t transfers, timeouts, refused, touch_reads, touch_errors;
} co5300_t;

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
    xSemaphoreGiveFromISR(((co5300_t *)ctx)->done, &woken);
    return woken == pdTRUE;
}

/* Panel commands and IO deletion can wait indefinitely for queued SPI.
 * A timed-out draw owns the strip and IO until its one completion arrives. */
static bool idle(co5300_t *d)
{
    if (d->pending && xSemaphoreTake(d->done, 0) != pdTRUE) return false;
    d->pending = false;
    return true;
}

static xiaotai_err_t close_touch(co5300_t *d)
{
    if (!d->touch) return XIAOTAI_OK;
    /* The bus owns retirement even on a failed removal. Never retry the
     * same handle here or advertise a clean touch rollback in that case. */
    const xiaotai_err_t err = xiaotai_i2c_bus_esp_rm_device(d->config.touch_bus, d->touch);
    d->touch = NULL;
    if (err != XIAOTAI_OK) d->retained = true;
    return err;
}

/* Before binding, an interrupted panel rollback can be retried on the
 * next open. Never tear down the IO from its ISR. */
static xiaotai_err_t close_all(co5300_t *d)
{
    if (!idle(d)) return XIAOTAI_ERR_TIMEOUT;
    const xiaotai_err_t touch = close_touch(d);
    if (d->panel && esp_lcd_panel_del(d->panel) != ESP_OK) return XIAOTAI_FAIL;
    d->panel = NULL;
    if (d->io && esp_lcd_panel_io_del(d->io) != ESP_OK) return XIAOTAI_FAIL;
    d->io = NULL;
    if (d->bus_ready && spi_bus_free(d->config.spi_host) != ESP_OK) return XIAOTAI_FAIL;
    d->bus_ready = false;
    xiaotai_mem_free(d->strip);
    d->strip = NULL;
    return touch;
}

/* NULL pixels only for the opening clear, using the freshly zeroed strip. */
static xiaotai_err_t draw(co5300_t *d, const xiaotai_rect_t *area, const uint8_t *pixels)
{
    if (!idle(d)) return XIAOTAI_ERR_TIMEOUT;
    for (uint32_t y = 0; y < area->height; y += d->rows) {
        const uint16_t n = (uint16_t)(area->height - y < d->rows ? area->height - y : d->rows);
        if (pixels) memcpy(d->strip, pixels + (size_t)y * area->width * 2u, (size_t)n * area->width * 2u);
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

static xiaotai_err_t touch_read(co5300_t *d, const uint8_t *reg, size_t reg_size, uint8_t *data, size_t size)
{
    return xiaotai_i2c_bus_esp_transmit_receive(d->config.touch_bus, d->touch, reg, reg_size, data, size,
                                                TOUCH_TIMEOUT_MS);
}

/* Point 0 (5 bytes), the point count, the marker. The controller holds the
 * report until the host acknowledges it. */
static xiaotai_err_t read_cst92xx(co5300_t *d, bool *pressed, uint16_t *x, uint16_t *y)
{
    static const uint8_t reg[] = {TOUCH_REPORT >> 8, TOUCH_REPORT & 0xff};
    static const uint8_t ack[] = {TOUCH_REPORT >> 8, TOUCH_REPORT & 0xff, TOUCH_MARKER};
    uint8_t raw[7];
    xiaotai_err_t err = touch_read(d, reg, sizeof reg, raw, sizeof raw);
    if (err == XIAOTAI_OK) {
        err = xiaotai_i2c_bus_esp_transmit(d->config.touch_bus, d->touch, ack, sizeof ack, TOUCH_TIMEOUT_MS);
    }
    if (err != XIAOTAI_OK) return err;
    *pressed = raw[6] == TOUCH_MARKER && (raw[5] & 0x7fu) && (raw[0] & 0x0eu) == TOUCH_PRESSED;
    *x = (uint16_t)((raw[1] << 4) | (raw[3] >> 4));
    *y = (uint16_t)((raw[2] << 4) | (raw[3] & 0x0fu));
    return XIAOTAI_OK;
}

static xiaotai_err_t read_cst820(co5300_t *d, bool *pressed, uint16_t *x, uint16_t *y)
{
    static const uint8_t reg = CST820_REPORT;
    uint8_t raw[5];
    const xiaotai_err_t err = touch_read(d, &reg, 1, raw, sizeof raw);
    if (err != XIAOTAI_OK) return err;
    *pressed = (raw[0] & 0x0fu) != 0;
    *x = (uint16_t)(((raw[1] & 0x0fu) << 8) | raw[2]);
    *y = (uint16_t)(((raw[3] & 0x0fu) << 8) | raw[4]);
    return XIAOTAI_OK;
}

static xiaotai_err_t open_touch(co5300_t *d)
{
    const xiaotai_display_co5300_config_t *c = &d->config;
    const uint8_t address = c->touch_address ? c->touch_address : TOUCH_DEFAULT_ADDRESS;
    xiaotai_err_t err = xiaotai_i2c_bus_probe(c->touch_bus, address);
    if (err != XIAOTAI_OK) return err;
    void *dev = NULL;
    err = xiaotai_i2c_bus_esp_add_device(c->touch_bus, address,
                                         c->touch_hz ? c->touch_hz : xiaotai_i2c_bus_hz(c->touch_bus), &dev);
    if (err == XIAOTAI_OK) d->touch = (i2c_master_dev_handle_t)dev;
    if (err == XIAOTAI_OK && c->touch_cst820) {
        /* A sleeping controller does not answer until it is touched. */
        static const uint8_t awake[] = {CST820_AUTO_SLEEP, 1};
        err = xiaotai_i2c_bus_esp_transmit(c->touch_bus, d->touch, awake, sizeof awake, TOUCH_TIMEOUT_MS);
    }
    return err;
}

static xiaotai_err_t prepare(co5300_t *d, bool bound, xiaotai_display_handles_t *handles)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->binding || d->retained) return XIAOTAI_ERR_BUSY;
    const xiaotai_display_co5300_config_t *c = &d->config;
    if (d->open && !bound && d->touch_error != XIAOTAI_OK) return d->touch_error;
    if (d->open && !idle(d)) return XIAOTAI_ERR_TIMEOUT;
    if (!d->open) {
        if (d->bus_ready) {
            const xiaotai_err_t rollback = close_all(d);
            if (rollback != XIAOTAI_OK) return rollback;
        }
        const spi_bus_config_t bus = {
            .sclk_io_num = c->sclk_pin, .data0_io_num = c->data_pins[0], .data1_io_num = c->data_pins[1],
            .data2_io_num = c->data_pins[2], .data3_io_num = c->data_pins[3],
            .max_transfer_sz = (int)(d->part.desc.transfer_pixels * 2u),
        };
        esp_err_t err = spi_bus_initialize(c->spi_host, &bus, SPI_DMA_CH_AUTO);
        d->bus_ready = err == ESP_OK;
        if (err == ESP_OK) {
            const esp_lcd_panel_io_spi_config_t io = {
                .cs_gpio_num = c->cs_pin, .dc_gpio_num = -1, .spi_mode = 0, .pclk_hz = c->hz,
                .trans_queue_depth = 10, .on_color_trans_done = on_transfer_done, .user_ctx = d,
                .lcd_cmd_bits = 32, .lcd_param_bits = 8, .flags.quad_mode = true,
            };
            err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)c->spi_host, &io, &d->io);
        }
        if (err == ESP_OK) {
            /* The controller driver copies what it needs at creation. */
            co5300_vendor_config_t vendor = {.init_cmds = d->init, .init_cmds_size = (uint16_t)c->init_count,
                                             .flags.use_qspi_interface = true};
            const esp_lcd_panel_dev_config_t dev = {
                .reset_gpio_num = c->reset_pin, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
                .bits_per_pixel = 16, .vendor_config = &vendor,
            };
            err = esp_lcd_new_panel_co5300(d->io, &dev, &d->panel);
        }
        if (err == ESP_OK) err = esp_lcd_panel_reset(d->panel);
        if (err == ESP_OK) err = esp_lcd_panel_init(d->panel);
        if (err == ESP_OK && c->gap_x) err = esp_lcd_panel_set_gap(d->panel, c->gap_x, 0);
        xiaotai_err_t result = from_esp(err);
        if (result == XIAOTAI_OK) {
            const xiaotai_rect_t frame = {0, 0, c->width, c->height};
            d->strip = xiaotai_mem_calloc(XIAOTAI_MEM_DMA, (size_t)c->width * d->rows, 2u);
            result = d->strip ? draw(d, &frame, NULL) : XIAOTAI_ERR_NO_MEM;
        }
        if (result == XIAOTAI_OK) result = from_esp(esp_lcd_panel_disp_on_off(d->panel, true));
        if (result == XIAOTAI_OK && c->touch_bus) {
            d->touch_error = open_touch(d);
            if (d->touch_error != XIAOTAI_OK)
                result = bound ? close_touch(d) : d->touch_error;
        }
        if (result != XIAOTAI_OK) {
            const xiaotai_err_t rollback = close_all(d);
            return rollback == XIAOTAI_OK ? result : rollback;
        }
        d->dark = false;
    }
    if (handles) {
        memset(handles, 0, sizeof(*handles));
        handles->panel = d->panel;
        handles->panel_io = d->io;
        handles->touch_error = d->touch_error;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t display_open(void *self, xiaotai_display_handles_t *handles)
{
    co5300_t *d = self;
    const xiaotai_err_t err = prepare(d, false, handles);
    if (err == XIAOTAI_OK) d->open = true;
    return err;
}

static xiaotai_err_t display_open_bound(void *self, xiaotai_display_bind_fn bind, void *ctx)
{
    co5300_t *d = self;
    if (!bind) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_display_handles_t handles;
    xiaotai_err_t err = prepare(d, true, &handles);
    if (err != XIAOTAI_OK) return err;

    bool released = false;
    d->binding = true;
    err = bind(ctx, &handles, &released);
    d->binding = false;
    if (err == XIAOTAI_OK) {
        d->open = true;
    } else if (!d->open) {
        /* Only this start's hardware may be rolled back. A failed binder
         * must release native access and the private strip must be idle. */
        if (!released || close_all(d) != XIAOTAI_OK) d->retained = true;
    }
    return err;
}

static xiaotai_err_t display_set_backlight(void *self, uint8_t percent)
{
    co5300_t *d = self;
    if (!d->open) return XIAOTAI_ERR_INVALID_STATE;
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (!idle(d)) return XIAOTAI_ERR_TIMEOUT;
    esp_err_t err = ESP_OK;
    if (!percent) {
        err = esp_lcd_panel_disp_on_off(d->panel, false);
        if (err == ESP_OK) d->dark = true;
        return from_esp(err);
    }
    if (!d->config.switch_only) err = esp_lcd_panel_co5300_set_brightness(d->panel, percent);
    if (err == ESP_OK && d->dark) err = esp_lcd_panel_disp_on_off(d->panel, true);
    if (err == ESP_OK) d->dark = false;
    return from_esp(err);
}

static xiaotai_err_t display_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    co5300_t *d = self;
    if (!d->open && !d->binding) return XIAOTAI_ERR_INVALID_STATE;
    if (!area || !pixels || !area->width || !area->height) return XIAOTAI_ERR_INVALID_ARG;
    if ((uint32_t)area->x + area->width > d->config.width || (uint32_t)area->y + area->height > d->config.height)
        return XIAOTAI_ERR_INVALID_ARG;
    if ((area->x | area->y | area->width | area->height) & 1u) {
        ++d->refused;
        return XIAOTAI_ERR_INVALID_ARG;
    }
    return draw(d, area, pixels);
}

static xiaotai_err_t display_read_touch(void *self, xiaotai_touch_point_t *points, size_t capacity, size_t *count)
{
    co5300_t *d = self;
    if (!count) return XIAOTAI_ERR_INVALID_ARG;
    *count = 0;
    if (!d->open || !d->touch) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_display_co5300_config_t *c = &d->config;
    bool pressed = false;
    uint16_t x = 0, y = 0;
    const xiaotai_err_t err = c->touch_cst820 ? read_cst820(d, &pressed, &x, &y) : read_cst92xx(d, &pressed, &x, &y);
    ++d->touch_reads;
    if (err != XIAOTAI_OK) {
        ++d->touch_errors;
        return err;
    }
    if (!pressed || !capacity || !points || x >= c->width || y >= c->height) return XIAOTAI_OK;
    if (c->touch_mirror_x) x = (uint16_t)(c->width - 1u - x);
    if (c->touch_mirror_y) y = (uint16_t)(c->height - 1u - y);
    points[0] = c->touch_swap_xy ? (xiaotai_touch_point_t){.x = y, .y = x} : (xiaotai_touch_point_t){.x = x, .y = y};
    *count = 1;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_display_co5300_create(const xiaotai_display_co5300_config_t *config,
                                            const xiaotai_display_t **out)
{
    if (!config || !out || !config->width || !config->height || !config->hz || (config->width | config->height) & 1u ||
        config->transfer_pixels / config->width < 2u || (config->init != NULL) != (config->init_count != 0) ||
        config->init_count > UINT16_MAX || (config->touch_swap_xy && config->width != config->height) ||
        (config->gap_x & 1u) || (uint32_t)config->gap_x + config->width > 65536u ||
        (config->touch_cst820 && (!config->touch_bus || config->touch_address != CST820_ADDRESS)))
        return XIAOTAI_ERR_INVALID_ARG;
    for (size_t i = 0; i < config->init_count; ++i)
        if (config->init[i].size && !config->init[i].data) return XIAOTAI_ERR_INVALID_ARG;
    co5300_t *d = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*d));
    if (!d) return XIAOTAI_ERR_NO_MEM;
    d->init = config->init_count ? xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, config->init_count, sizeof(*d->init)) : NULL;
    d->done = xSemaphoreCreateBinary();
    if ((config->init_count && !d->init) || !d->done) {
        if (d->done) vSemaphoreDelete(d->done);
        xiaotai_mem_free(d->init);
        xiaotai_mem_free(d);
        return XIAOTAI_ERR_NO_MEM;
    }
    for (size_t i = 0; i < config->init_count; ++i) {
        const xiaotai_display_co5300_command_t *c = &config->init[i];
        d->init[i] = (co5300_lcd_init_cmd_t){.cmd = c->command, .data = c->data, .data_bytes = c->size,
                                            .delay_ms = c->delay_ms};
    }
    d->config = *config;
    uint32_t rows = (config->transfer_pixels / config->width) & ~1u;
    if (rows > config->height) rows = config->height;
    const uint32_t strip_rows = (STRIP_PIXELS / config->width) & ~1u;
    d->rows = (uint16_t)(strip_rows < rows ? strip_rows : rows);
    if (!d->rows) d->rows = 2;
    d->part.desc = (xiaotai_display_desc_t){
        .width = config->width, .height = config->height,
        .pixel = XIAOTAI_PIXEL_RGB565, .touch = config->touch_bus != NULL, .render = XIAOTAI_RENDER_PARTIAL,
        .transfer_pixels = rows * config->width,
        .flags = XIAOTAI_DISPLAY_SWAP_BYTES |
                 (config->switch_only ? 0 : XIAOTAI_DISPLAY_DIMMABLE) |
                 XIAOTAI_DISPLAY_EVEN_AREAS | XIAOTAI_DISPLAY_EVEN_ROWS,
    };
    d->part.open = display_open;
    d->part.open_bound = display_open_bound;
    d->part.set_backlight = display_set_backlight;
    d->part.present = display_present;
    d->part.read_touch = config->touch_bus ? display_read_touch : NULL;
    d->part.self = d;
    *out = &d->part;
    return XIAOTAI_OK;
}

void xiaotai_display_co5300_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!display || !write) return;
    const co5300_t *d = display->self;
    char line[160];
    snprintf(line, sizeof(line),
             "display co5300 %ux%u qspi %u MHz: %s, %u transfers, %u timeouts, %u odd areas refused",
             (unsigned)display->desc.width, (unsigned)display->desc.height, (unsigned)(d->config.hz / 1000000u),
             d->open ? "open" : "closed", (unsigned)d->transfers, (unsigned)d->timeouts, (unsigned)d->refused);
    write(ctx, line);
    if (!d->config.touch_bus) return;
    snprintf(line, sizeof(line), "touch %s at 0x%02x: open 0x%x, %u reads, %u read errors",
             d->config.touch_cst820 ? "cst820" : "cst92xx",
             (unsigned)(d->config.touch_address ? d->config.touch_address : TOUCH_DEFAULT_ADDRESS),
             (unsigned)d->touch_error, (unsigned)d->touch_reads, (unsigned)d->touch_errors);
    write(ctx, line);
}
