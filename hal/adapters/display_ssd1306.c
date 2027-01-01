// SPDX-License-Identifier: MIT
/* xiaotai/drivers/display_ssd1306.h: SSD1306 over the shared I2C bus. Only the
 * bus API (xiaotai_i2c_bus_write) and the port's memory; no ESP-IDF type. */
#include "xiaotai/drivers/display_ssd1306.h"
#include "xiaotai/hal.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/port/mem.h"

#define DEFAULT_ADDRESS 0x3c
#define PAGE_ROWS 8U
#define CONTROL_COMMANDS 0x00
#define CONTROL_DATA 0x40
#define MAX_WIDTH 128U
/* Luminance (0..255) from which a pixel is lit: the status panel's dark
 * backgrounds (up to about 80) stay off, its text colours (140 and up) light. */
#define LIT_FROM 100U

typedef struct {
    xiaotai_display_t display;
    xiaotai_display_ssd1306_config_t config;
    uint8_t *pages;           /* width * height / 8: bit n of a byte is row 8 * page + n */
    enum { OLED_CLOSED, OLED_STARTING, OLED_BINDING, OLED_OPEN, OLED_RETAINED } state;
    bool on;
    uint32_t presents, pages_sent, errors;
    xiaotai_err_t last_error;
} ssd1306_t;

static ssd1306_t s_part;
static bool s_created;

static xiaotai_err_t note(ssd1306_t *d, xiaotai_err_t err)
{
    if (err != XIAOTAI_OK) {
        ++d->errors;
        d->last_error = err;
    }
    return err;
}

static xiaotai_err_t commands(ssd1306_t *d, const uint8_t *list, size_t count)
{
    uint8_t buffer[32];
    if (count + 1U > sizeof buffer) return XIAOTAI_ERR_INVALID_ARG;
    buffer[0] = CONTROL_COMMANDS;
    memcpy(buffer + 1, list, count);
    return note(d, xiaotai_i2c_bus_write(d->config.bus, d->config.address, buffer, count + 1U));
}

/* Sends columns [x0, x1] of pages [p0, p1] from the page buffer. */
static xiaotai_err_t send_pages(ssd1306_t *d, unsigned x0, unsigned x1, unsigned p0, unsigned p1)
{
    const uint8_t window[] = {0x21, (uint8_t)x0, (uint8_t)x1, 0x22, (uint8_t)p0, (uint8_t)p1};
    xiaotai_err_t err = commands(d, window, sizeof window);
    uint8_t data[1U + MAX_WIDTH];
    data[0] = CONTROL_DATA;
    const size_t columns = x1 - x0 + 1U;
    for (unsigned page = p0; page <= p1 && err == XIAOTAI_OK; ++page) {
        memcpy(data + 1, d->pages + (size_t)page * d->config.width + x0, columns);
        err = note(d, xiaotai_i2c_bus_write(d->config.bus, d->config.address, data, columns + 1U));
        if (err == XIAOTAI_OK) ++d->pages_sent;
    }
    return err;
}

static xiaotai_err_t initialize(ssd1306_t *d)
{
    const xiaotai_display_ssd1306_config_t *c = &d->config;
    /* Display off; clock; multiplex; offset 0; start line 0; charge pump on;
     * horizontal addressing; segment remap and COM scan; COM pins; contrast;
     * pre-charge; VCOMH; follow RAM; not inverted. */
    const uint8_t init[] = {
        0xae, 0xd5, 0x80, 0xa8, (uint8_t)(c->height - 1U), 0xd3, 0x00, 0x40, 0x8d, 0x14, 0x20, 0x00,
        c->mirror_x ? 0xa1 : 0xa0, c->mirror_y ? 0xc8 : 0xc0, 0xda, c->height == 64U ? 0x12 : 0x02,
        0x81, 0xcf, 0xd9, 0xf1, 0xdb, 0x40, 0xa4, 0xa6,
    };
    xiaotai_err_t err = commands(d, init, sizeof init);
    if (err != XIAOTAI_OK) return err;
    memset(d->pages, 0, (size_t)c->width * c->height / PAGE_ROWS);
    d->on = false;
    return send_pages(d, 0, c->width - 1U, 0, c->height / PAGE_ROWS - 1U);
}

static xiaotai_err_t open_part(void *self, xiaotai_display_handles_t *handles)
{
    ssd1306_t *d = self;
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != OLED_CLOSED && d->state != OLED_OPEN) return XIAOTAI_ERR_BUSY;
    if (handles) memset(handles, 0, sizeof *handles);
    if (d->state == OLED_OPEN) return XIAOTAI_OK;
    d->state = OLED_STARTING;
    const xiaotai_err_t err = initialize(d);
    d->state = err == XIAOTAI_OK ? OLED_OPEN : OLED_CLOSED;
    return err;
}

static xiaotai_err_t open_bound(void *self, xiaotai_display_bind_fn bind, void *ctx)
{
    ssd1306_t *d = self;
    if (!d || !bind) return XIAOTAI_ERR_INVALID_ARG;
    const bool borrowed = d->state == OLED_OPEN;
    xiaotai_display_handles_t handles;
    xiaotai_err_t err = open_part(self, &handles);
    if (err != XIAOTAI_OK) return err;
    d->state = OLED_BINDING;
    bool released = false;
    err = bind(ctx, &handles, &released);
    /* Synchronous writes have drained, the new panel is off and the page
     * buffer belongs to the part, not the binding. A retry clears it anew. */
    if (borrowed || err == XIAOTAI_OK) d->state = OLED_OPEN;
    else d->state = released ? OLED_CLOSED : OLED_RETAINED;
    return err;
}

static xiaotai_err_t set_backlight(void *self, uint8_t percent)
{
    ssd1306_t *d = self;
    if (d->state != OLED_OPEN) return XIAOTAI_ERR_INVALID_STATE;
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (percent == 0) {
        const uint8_t off = 0xae;
        const xiaotai_err_t err = commands(d, &off, 1);
        if (err == XIAOTAI_OK) d->on = false;
        return err;
    }
    const uint8_t on[] = {0x81, (uint8_t)((percent * 255U + 50U) / 100U), 0xaf};
    const xiaotai_err_t err = commands(d, on, sizeof on);
    if (err == XIAOTAI_OK) d->on = true;
    return err;
}

static bool lit(uint16_t pixel)
{
    const unsigned r = (pixel >> 11) & 0x1fU, g = (pixel >> 5) & 0x3fU, b = pixel & 0x1fU;
    /* 0.299 R + 0.587 G + 0.114 B on 8-bit channels. */
    const unsigned y = (299U * (r * 255U / 31U) + 587U * (g * 255U / 63U) + 114U * (b * 255U / 31U)) / 1000U;
    return y >= LIT_FROM;
}

static xiaotai_err_t present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    ssd1306_t *d = self;
    if (d->state != OLED_OPEN && d->state != OLED_BINDING) return XIAOTAI_ERR_INVALID_STATE;
    const unsigned width = d->config.width, height = d->config.height;
    if (!area || !pixels || !area->width || !area->height || area->x >= width || area->y >= height ||
        area->width > width - area->x || area->height > height - area->y)
        return XIAOTAI_ERR_INVALID_ARG;
    const uint16_t *source = pixels;
    for (unsigned r = 0; r < area->height; ++r) {
        const unsigned y = area->y + r;
        uint8_t *page = d->pages + (size_t)(y / PAGE_ROWS) * width;
        const uint8_t bit = (uint8_t)(1U << (y % PAGE_ROWS));
        for (unsigned c = 0; c < area->width; ++c) {
            if (lit(source[(size_t)r * area->width + c])) page[area->x + c] |= bit;
            else page[area->x + c] &= (uint8_t)~bit;
        }
    }
    ++d->presents;
    return send_pages(d, area->x, area->x + area->width - 1U, area->y / PAGE_ROWS,
                      (area->y + area->height - 1U) / PAGE_ROWS);
}

xiaotai_err_t xiaotai_display_ssd1306_create(const xiaotai_display_ssd1306_config_t *config,
                                             const xiaotai_display_t **out)
{
    if (!config || !out || !config->bus || config->address > 0x7f || config->width == 0 ||
        config->width > MAX_WIDTH || (config->height != 64U && config->height != 32U))
        return XIAOTAI_ERR_INVALID_ARG;
    if (s_created) return XIAOTAI_ERR_INVALID_STATE;
    ssd1306_t *d = &s_part;
    memset(d, 0, sizeof *d);
    d->config = *config;
    if (!d->config.address) d->config.address = DEFAULT_ADDRESS;
    d->pages = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, (size_t)config->width * config->height / PAGE_ROWS, 1);
    if (!d->pages) return XIAOTAI_ERR_NO_MEM;
    d->display.desc.width = config->width;
    d->display.desc.height = config->height;
    d->display.desc.pixel = XIAOTAI_PIXEL_RGB565;
    d->display.desc.render = XIAOTAI_RENDER_PARTIAL;
    d->display.desc.transfer_pixels = (uint32_t)config->width * PAGE_ROWS;
    d->display.open = open_part;
    d->display.open_bound = open_bound;
    d->display.set_backlight = set_backlight;
    d->display.present = present;
    d->display.self = d;
    s_created = true;
    *out = &d->display;
    return XIAOTAI_OK;
}

void xiaotai_display_ssd1306_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!display || !write) return;
    const ssd1306_t *d = display->self;
    char line[128];
    snprintf(line, sizeof line,
             "ssd1306 at 0x%02x: %ux%u, open %s, on %s, presents %lu, pages sent %lu, errors %lu (last 0x%x)",
             (unsigned)d->config.address, (unsigned)d->config.width, (unsigned)d->config.height,
             d->state == OLED_OPEN ? "yes" : "no", d->on ? "yes" : "no", (unsigned long)d->presents,
             (unsigned long)d->pages_sent, (unsigned long)d->errors, (unsigned)d->last_error);
    write(ctx, line);
}
