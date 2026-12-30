// SPDX-License-Identifier: MIT
#include "sh1106.h"
#include <string.h>

enum { WIDTH = 128, PAGES = 8 };

static int lock(sh1106_t *d)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    return atomic_exchange(&d->busy, true) ? XIAOTAI_ERR_BUSY : 0;
}

static int finish(sh1106_t *d, int err)
{
    atomic_store(&d->busy, false);
    return err;
}

static int send_bytes(sh1106_t *d, const uint8_t *tx, uint32_t n, uint32_t ms)
{
    return d->ops->transfer(d->bus, d->address, tx, n, NULL, 0, ms);
}

static int write_page(sh1106_t *d, unsigned page, const uint8_t *src, uint32_t ms)
{
    /* The 132-column RAM does not wrap at the visible right edge.
     * col <= 4, so the upper column nibble is always zero. */
    uint8_t cursor[] = {0, 0xb0 | page, d->col, 0x10};
    int err = send_bytes(d, cursor, sizeof cursor, ms);
    uint8_t tx[1 + WIDTH] = {0x40};
    for (unsigned x = 0; !err && x < WIDTH;) {
        unsigned n = WIDTH - x;
        if (n > d->payload)
            n = d->payload;
        if (src)
            memcpy(tx + 1, src + x, n);
        err = send_bytes(d, tx, 1 + n, ms);
        x += n;
    }
    return err;
}

static int shutdown_panel(sh1106_t *d, uint32_t ms)
{
    if (d->state == SH1106_CLOSED)
        return 0;
    if (d->state != SH1106_SLEEP) {
        /* A truncated command may still consume one parameter. Prefix
         * OFF with a NOP on recovery so OFF itself cannot be consumed. */
        const uint8_t recover[] = {0, 0xe3, 0xae};
        const uint8_t off[] = {0, 0xae};
        int err = d->state == SH1106_CLOSE_ONLY ? send_bytes(d, recover, sizeof recover, ms)
                                                : send_bytes(d, off, sizeof off, ms);
        if (err) {
            d->state = SH1106_CLOSE_ONLY;
            return err;
        }
    }
    d->state = SH1106_CLOSED;
    d->bus = NULL;
    d->ops = NULL;
    return 0;
}

static int initialize(sh1106_t *d, const sh1106_config_t *cfg, uint32_t ms)
{
    /* SH1106 command table: display off, clock, multiplex, offset, start
     * line, internal DC-DC, segment/COM mapping, pads, contrast, RAM mode. */
    const struct {
        uint8_t n, tx[3];
    } setup[] = {
        {2, {0, 0xae}}, {3, {0, 0xd5, 0x80}}, {3, {0, 0xa8, 0x3f}}, {3, {0, 0xd3, 0}},
        {2, {0, 0x40}}, {3, {0, 0xad, 0x8b}}, {2, {0, cfg->mirror_x ? 0xa1 : 0xa0}},
        {2, {0, cfg->mirror_y ? 0xc8 : 0xc0}}, {3, {0, 0xda, 0x12}},
        {3, {0, 0x81, cfg->contrast}}, {2, {0, 0xa4}}, {2, {0, cfg->invert ? 0xa7 : 0xa6}}
    };
    for (size_t i = 0; i < sizeof setup / sizeof *setup; i++) {
        int err = send_bytes(d, setup[i].tx, setup[i].n, ms);
        if (err)
            return err;
    }
    for (unsigned p = 0; p < PAGES; p++) {
        int err = write_page(d, p, NULL, ms);
        if (err)
            return err;
    }
    const uint8_t on[] = {0, 0xaf};
    return send_bytes(d, on, sizeof on, ms);
}

static int open_panel(sh1106_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const sh1106_config_t *cfg, uint32_t ms)
{
    if (!query || !bus || !cfg || (cfg->address != 0x3c && cfg->address != 0x3d) || cfg->col > 4)
        return XIAOTAI_ERR_INVALID_ARG;
    int err = lock(d);
    if (err)
        return err;
    if (d->state != SH1106_CLOSED)
        return finish(d, XIAOTAI_ERR_INVALID_STATE);

    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof *cap || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || cap->limit < 4 ||
        cap->ops_size < sizeof(xiaotai_i2c_ops_t) || !cap->ops)
        return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_i2c_ops_t *ops = cap->ops;
    if (!ops->open || !ops->transfer || !ops->close)
        return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);

    d->ops = ops;
    d->bus = bus;
    d->address = cfg->address;
    d->col = cfg->col;
    d->payload = cap->limit - 1;
    d->state = SH1106_CLOSE_ONLY;
    err = initialize(d, cfg, ms);
    if (err)
        (void)shutdown_panel(d, ms);
    else
        d->state = SH1106_ACTIVE;
    return finish(d, err);
}

const sh1106_driver_t sh1106_driver = {"SH1106", open_panel};

int sh1106_pages(sh1106_t *d, uint32_t first, const uint8_t *src, size_t bytes, uint32_t ms)
{
    if (!src || first >= PAGES || !bytes || bytes % WIDTH || bytes > (PAGES - first) * WIDTH)
        return XIAOTAI_ERR_INVALID_ARG;
    int err = lock(d);
    if (err)
        return err;
    if (d->state != SH1106_ACTIVE)
        return finish(d, XIAOTAI_ERR_INVALID_STATE);
    for (size_t i = 0; !err && i < bytes; i += WIDTH)
        err = write_page(d, first++, src + i, ms);
    return finish(d, err);
}

static int setting(sh1106_t *d, const uint8_t *tx, uint32_t n, uint32_t ms)
{
    int err = lock(d);
    if (err)
        return err;
    if (d->state != SH1106_ACTIVE)
        return finish(d, XIAOTAI_ERR_INVALID_STATE);
    err = send_bytes(d, tx, n, ms);
    if (err)
        d->state = SH1106_CLOSE_ONLY;
    return finish(d, err);
}

int sh1106_contrast(sh1106_t *d, uint8_t value, uint32_t ms)
{
    const uint8_t tx[] = {0, 0x81, value};
    return setting(d, tx, sizeof tx, ms);
}

int sh1106_invert(sh1106_t *d, bool invert, uint32_t ms)
{
    const uint8_t tx[] = {0, invert ? 0xa7 : 0xa6};
    return setting(d, tx, sizeof tx, ms);
}

int sh1106_power(sh1106_t *d, bool on, uint32_t ms)
{
    int err = lock(d);
    if (err)
        return err;
    if (d->state != SH1106_ACTIVE && d->state != SH1106_SLEEP)
        return finish(d, XIAOTAI_ERR_INVALID_STATE);
    sh1106_state_t next = on ? SH1106_ACTIVE : SH1106_SLEEP;
    if (d->state != next) {
        const uint8_t tx[] = {0, on ? 0xaf : 0xae};
        err = send_bytes(d, tx, sizeof tx, ms);
        d->state = err ? SH1106_CLOSE_ONLY : next;
    }
    return finish(d, err);
}

int sh1106_close(sh1106_t *d, uint32_t ms)
{
    int err = lock(d);
    if (err)
        return err;
    return finish(d, shutdown_panel(d, ms));
}
