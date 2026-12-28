// SPDX-License-Identifier: MIT
#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include "xiaotai/port/spi.h"

/* The fixture keeps the actual address borrowed even after notifying. */
static struct {
    xiaotai_spi_panel_config_t config;
    void *device, *io;
    const void *pending;
    xiaotai_spi_panel_done_t done;
    void *ctx;
    bool hold, signalled, reject, stall_drain;
    unsigned hold_at, submissions, waits, cancels;
    int result;
} dma;

static void dma_complete(void)
{
    assert(dma.pending && !dma.signalled);
    dma.done(dma.ctx);
    dma.signalled = true;
}

static int unused_open(uint32_t a, uint32_t b, uint32_t c, uint32_t d, xiaotai_spi_t **p)
{ (void)a; (void)b; (void)c; (void)d; (void)p; return XIAOTAI_FAIL; }
static int unused_io(xiaotai_spi_t *p, const xiaotai_spi_segment_t *s, uint32_t n, uint32_t ms)
{ (void)p; (void)s; (void)n; (void)ms; return XIAOTAI_FAIL; }
static int unused_close(xiaotai_spi_t *p) { (void)p; return XIAOTAI_FAIL; }

static int fake_open(const xiaotai_spi_panel_config_t *c, xiaotai_spi_panel_t **p, uint32_t *align)
{
    assert(c->struct_size == sizeof(*c) && c->max_bytes && !dma.pending);
    dma.config = *c;
    dma.device = &dma;
    dma.io = &dma.config;
    *p = (xiaotai_spi_panel_t *)&dma;
    *align = 4;
    return 0;
}

static int fake_binding(xiaotai_spi_panel_t *p, void **dev, void **io)
{
    assert(p && !dma.pending);
    *dev = dma.device;
    *io = dma.io;
    return 0;
}

static int fake_control(xiaotai_spi_panel_t *p, uint32_t op, uint32_t value, uint32_t ms)
{ (void)p; (void)op; (void)value; (void)ms; return 0; }
static int fake_init(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_cmd_t *cmds, uint32_t n, uint32_t ms)
{ (void)p; (void)cmds; (void)n; (void)ms; return 0; }
static int fake_close(xiaotai_spi_panel_t *p, uint32_t ms)
{ (void)p; (void)ms; assert(!dma.pending); return 0; }

static int fake_submit(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_rect_t *r, const uint8_t *color,
                       uint32_t bytes, xiaotai_spi_panel_done_t done, void *ctx)
{
    assert(p && color && done && !dma.pending && !dma.signalled);
    assert(bytes == r->width * r->height * 2 && bytes <= dma.config.max_bytes);
    if (dma.reject) return XIAOTAI_FAIL;
    ++dma.submissions;
    dma.pending = color;
    dma.done = done;
    dma.ctx = ctx;
    if (!dma.hold && dma.submissions != dma.hold_at) dma_complete();
    return 0;
}

static int fake_wait(xiaotai_spi_panel_t *p, uint32_t ms, int *result)
{
    assert(p && dma.pending);
    if (ms) ++dma.waits;
    if (!dma.signalled || dma.stall_drain) return XIAOTAI_ERR_TIMEOUT;
    dma.signalled = false;
    dma.pending = NULL;
    *result = dma.result;
    return 0;
}

static int fake_cancel(xiaotai_spi_panel_t *p, uint32_t ms)
{
    int ignored;
    (void)ms;
    ++dma.cancels;
    return fake_wait(p, 0, &ignored);
}

static xiaotai_spi_panel_ops_t panel_ops = {
    {unused_open, unused_io, unused_close}, fake_open, fake_control, fake_init, fake_binding,
    fake_submit, fake_wait, fake_cancel, fake_close,
};
static xiaotai_chip_cap_t panel_cap = {
    .struct_size = sizeof(panel_cap), .id = XIAOTAI_CHIP_SPI, .major = 1, .minor = 1,
    .features = XIAOTAI_SPI_PANEL, .limit = 4092, .ops_size = sizeof(panel_ops), .ops = &panel_ops,
};
static const xiaotai_chip_cap_t *panel_query(uint32_t id)
{
    static const xiaotai_chip_cap_t discovery = {
        .struct_size = sizeof(discovery), .id = XIAOTAI_CHIP_DISCOVERY, .major = 1,
        .minor = XIAOTAI_CHIP_API_VERSION_MINOR,
    };
    return id == XIAOTAI_CHIP_DISCOVERY ? &discovery : id == XIAOTAI_CHIP_SPI ? &panel_cap : NULL;
}
