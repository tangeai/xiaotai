// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include "output_query.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/spi.h"

#define PANEL_TIMEOUT_MS 1000u
#define STRIP_PIXELS 2048u

typedef struct {
    const xiaotai_spi_panel_ops_t *ops;
    xiaotai_spi_panel_t *handle;
    uint8_t *strip;
    uint32_t alignment, transfers, timeouts;
    bool cancelling;
} panel_transfer_t;

static inline int panel_discover(panel_transfer_t *t)
{
    if (!xiaotai_output_query) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *c = xiaotai_output_query(XIAOTAI_CHIP_DISCOVERY);
    if (!c) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->id != XIAOTAI_CHIP_DISCOVERY || c->major != XIAOTAI_CHIP_API_VERSION_MAJOR ||
        c->limit || c->ops || c->ops_size) return XIAOTAI_ERR_NOT_SUPPORTED;
    c = xiaotai_output_query(XIAOTAI_CHIP_SPI);
    if (!c) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->id != XIAOTAI_CHIP_SPI || c->major != XIAOTAI_SPI_API_VERSION_MAJOR ||
        c->minor < 1 || !(c->features & XIAOTAI_SPI_PANEL) || !c->limit || !c->ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (c->ops_size < sizeof(*t->ops)) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_spi_panel_ops_t *o = c->ops;
    if (!o->base.open || !o->base.transfer || !o->base.close || !o->open_panel || !o->control ||
        !o->init || !o->binding || !o->submit || !o->wait || !o->cancel || !o->close_panel)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    t->ops = o;
    return 0;
}

static inline int panel_allocate(panel_transfer_t *t, uint32_t pixels)
{
    if (t->strip) return 0;
    if (!t->alignment || (t->alignment & (t->alignment - 1))) return XIAOTAI_ERR_INVALID_RESPONSE;
    if (t->alignment <= _Alignof(uint32_t))
        t->strip = xiaotai_mem_calloc(XIAOTAI_MEM_DMA, pixels, 2);
    else {
        t->strip = xiaotai_mem_aligned(XIAOTAI_MEM_DMA, t->alignment, pixels * 2u);
        if (t->strip) memset(t->strip, 0, pixels * 2u);
    }
    return t->strip ? 0 : XIAOTAI_ERR_NO_MEM;
}

static inline int panel_control(panel_transfer_t *t, uint32_t op, uint32_t value)
{
    return t->ops->control(t->handle, op, value, PANEL_TIMEOUT_MS);
}

static inline int panel_drain(panel_transfer_t *t)
{
    if (!t->cancelling) return 0;
    int err = t->ops->cancel(t->handle, 0);
    if (!err) t->cancelling = false;
    return err;
}

/* Synchronous presenter waits directly. A notification cannot release the strip. */
static inline void panel_done(void *ctx) { (void)ctx; }

static inline int panel_send(panel_transfer_t *t, uint32_t x, uint32_t y, uint32_t width, uint32_t rows)
{
    const xiaotai_spi_panel_rect_t r = {x, y, width, rows};
    int err = t->ops->submit(t->handle, &r, t->strip, width * rows * 2u, panel_done, NULL);
    if (err) return err;
    ++t->transfers;
    int result;
    err = t->ops->wait(t->handle, PANEL_TIMEOUT_MS, &result);
    if (err) {
        t->cancelling = true;
        (void)panel_drain(t);
    } else err = result;
    if (err == XIAOTAI_ERR_TIMEOUT) ++t->timeouts;
    return err;
}

static inline int panel_release(panel_transfer_t *t)
{
    if (!t->handle) return 0;
    int err = t->ops->close_panel(t->handle, PANEL_TIMEOUT_MS);
    if (err) return err;
    t->handle = NULL;
    xiaotai_mem_free(t->strip);
    t->strip = NULL;
    return 0;
}
