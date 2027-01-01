// SPDX-License-Identifier: MIT
/* Quad SPI AMOLED with optional CST92xx or CST820 touch. */
#include "panel_transfer.h"
#include "xiaotai/drivers/display_co5300.h"
#include "xiaotai/hal.h"

#include <stdio.h>
#include <string.h>

#include "i2c_bus_esp.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define TOUCH_DEFAULT_ADDRESS 0x5a
#define TOUCH_TIMEOUT_MS 50
#define TOUCH_REPORT 0xD000u
#define TOUCH_MARKER 0xABu
#define TOUCH_PRESSED 0x06u   /* low nibble of a point's first byte, bit 0 ignored */
#define CST820_ADDRESS 0x15
#define CST820_REPORT 0x02u   /* finger count, X high, X low, Y high, Y low */
#define CST820_AUTO_SLEEP 0xfeu  /* non-zero: no automatic standby */
typedef struct {
    xiaotai_display_t part;
    xiaotai_display_co5300_config_t config;
    xiaotai_spi_panel_cmd_t *init;
    bool open, binding, retained, dark;
    uint16_t rows;
    panel_transfer_t tx;
    void *touch;
    xiaotai_err_t touch_error;
    uint32_t refused, touch_reads, touch_errors;
} co5300_t;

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
    int err = panel_drain(&d->tx);
    if (err) return err;
    if (d->tx.handle && !d->dark) {
        /* Once close starts only close itself can be retried. */
        (void)panel_control(&d->tx, XIAOTAI_SPI_PANEL_DISPLAY, 0);
        d->dark = true;
    }
    const int touch = close_touch(d);
    err = panel_release(&d->tx);
    return err ? err : touch;
}

/* NULL pixels only for the opening clear, using the freshly zeroed strip. */
static xiaotai_err_t draw(co5300_t *d, const xiaotai_rect_t *area, const uint8_t *pixels)
{
    if (panel_drain(&d->tx)) return XIAOTAI_ERR_TIMEOUT;
    for (uint32_t y = 0; y < area->height; y += d->rows) {
        const uint16_t n = (uint16_t)(area->height - y < d->rows ? area->height - y : d->rows);
        if (pixels) memcpy(d->tx.strip, pixels + (size_t)y * area->width * 2u, (size_t)n * area->width * 2u);
        int err = panel_send(&d->tx, area->x, area->y + y, area->width, n);
        if (err) return err;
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
    if (err == XIAOTAI_OK) d->touch = dev;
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
    if (d->open && panel_drain(&d->tx)) return XIAOTAI_ERR_TIMEOUT;
    if (!d->open) {
        if (d->tx.handle) {
            const xiaotai_err_t rollback = close_all(d);
            if (rollback != XIAOTAI_OK) return rollback;
        }
        panel_transfer_t *t = &d->tx;
        int result = panel_discover(t);
        if (result) return result;
        const xiaotai_spi_panel_config_t cfg = {
            .struct_size = sizeof(cfg), .profile = XIAOTAI_SPI_PANEL_CO5300, .controller = c->spi_host,
            .sclk = c->sclk_pin, .cs = c->cs_pin, .dc = UINT32_MAX, .reset = c->reset_pin, .hz = c->hz,
            .data = {c->data_pins[0], c->data_pins[1], c->data_pins[2], c->data_pins[3]},
            .width = c->width, .height = c->height, .gap_x = c->gap_x,
            .max_bytes = d->part.desc.transfer_pixels * 2u,
        };
        d->dark = true;
        result = t->ops->open_panel(&cfg, &t->handle, &t->alignment);
        if (!result) result = panel_control(t, XIAOTAI_SPI_PANEL_RESET, 0);
        if (!result) result = t->ops->init(t->handle, d->init, c->init_count, PANEL_TIMEOUT_MS);
        if (!result) result = panel_allocate(t, c->width * (uint32_t)d->rows);
        if (!result) {
            const xiaotai_rect_t frame = {0, 0, c->width, c->height};
            result = draw(d, &frame, NULL);
        }
        if (!result) result = panel_control(t, XIAOTAI_SPI_PANEL_DISPLAY, 1);
        if (!result) d->dark = false;
        if (result == XIAOTAI_OK && c->touch_bus) {
            d->touch_error = open_touch(d);
            if (d->touch_error != XIAOTAI_OK)
                result = bound ? close_touch(d) : d->touch_error;
        }
        if (result != XIAOTAI_OK) {
            const xiaotai_err_t rollback = close_all(d);
            return rollback == XIAOTAI_OK ? result : rollback;
        }
    }
    if (handles) {
        xiaotai_display_handles_t h = {.touch_error = d->touch_error};
        int err = d->tx.ops->binding(d->tx.handle, &h.panel, &h.panel_io);
        if (err) {
            if (!d->open) (void)close_all(d);
            return err;
        }
        *handles = h;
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
    if (!err && panel_drain(&d->tx)) err = XIAOTAI_ERR_TIMEOUT;
    if (err == XIAOTAI_OK) {
        d->open = true;
    } else if (!d->open) {
        /* Only this start's hardware may be rolled back. A failed binder
         * must release native access and the private strip must be idle. */
        if (!released) d->retained = true;
        else (void)close_all(d);
    }
    return err;
}

static xiaotai_err_t display_set_backlight(void *self, uint8_t percent)
{
    co5300_t *d = self;
    if (!d->open) return XIAOTAI_ERR_INVALID_STATE;
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (panel_drain(&d->tx)) return XIAOTAI_ERR_TIMEOUT;
    int err = 0;
    if (!percent) {
        err = panel_control(&d->tx, XIAOTAI_SPI_PANEL_DISPLAY, 0);
        if (!err) d->dark = true;
        return err;
    }
    if (!d->config.switch_only) err = panel_control(&d->tx, XIAOTAI_SPI_PANEL_BRIGHTNESS, percent);
    if (!err && d->dark) err = panel_control(&d->tx, XIAOTAI_SPI_PANEL_DISPLAY, 1);
    if (!err) d->dark = false;
    return err;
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
    if (config->transfer_pixels > UINT32_MAX / 2u) return XIAOTAI_ERR_INVALID_SIZE;
    for (size_t i = 0; i < config->init_count; ++i)
        if (config->init[i].size && !config->init[i].data) return XIAOTAI_ERR_INVALID_ARG;
    co5300_t *d = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*d));
    if (!d) return XIAOTAI_ERR_NO_MEM;
    d->init = config->init_count ? xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, config->init_count, sizeof(*d->init)) : NULL;
    if (config->init_count && !d->init) {
        xiaotai_mem_free(d);
        return XIAOTAI_ERR_NO_MEM;
    }
    for (size_t i = 0; i < config->init_count; ++i) {
        const xiaotai_display_co5300_command_t *c = &config->init[i];
        d->init[i] = (xiaotai_spi_panel_cmd_t){c->command, c->size, c->delay_ms, c->data};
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
             d->open ? "open" : "closed", (unsigned)d->tx.transfers, (unsigned)d->tx.timeouts, (unsigned)d->refused);
    write(ctx, line);
    if (!d->config.touch_bus) return;
    snprintf(line, sizeof(line), "touch %s at 0x%02x: open 0x%x, %u reads, %u read errors",
             d->config.touch_cst820 ? "cst820" : "cst92xx",
             (unsigned)(d->config.touch_address ? d->config.touch_address : TOUCH_DEFAULT_ADDRESS),
             (unsigned)d->touch_error, (unsigned)d->touch_reads, (unsigned)d->touch_errors);
    write(ctx, line);
}
