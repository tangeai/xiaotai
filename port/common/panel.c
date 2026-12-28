// SPDX-License-Identifier: MIT
#include "panel_internal.h"
#include <string.h>

static bool overlap(const void *a, size_t n, const void *b, size_t m)
{
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return x <= y ? y - x < n : x - y < m;
}

static int validate(const xiaotai_spi_panel_config_t *c, const uint32_t *pins)
{
    bool quad = c->profile == XIAOTAI_SPI_PANEL_CO5300;
    uint32_t width = c->flags & XIAOTAI_SPI_PANEL_SWAP_XY ? c->height : c->width;
    if (c->profile > XIAOTAI_SPI_PANEL_CO5300 || c->mode > 3 || !c->hz || c->flags & ~31u ||
        !c->width || !c->height || c->width > UINT16_MAX || c->height > UINT16_MAX ||
        c->gap_x > 65536u - width || c->sclk == UINT32_MAX || c->data[0] == UINT32_MAX ||
        (c->dc == UINT32_MAX) != quad ||
        (quad && (c->mode || ((c->width | c->height | c->gap_x) & 1))))
        return XIAOTAI_ERR_INVALID_ARG;
    for (unsigned i = 1; i < 4; ++i)
        if ((c->data[i] != UINT32_MAX) != quad) return XIAOTAI_ERR_INVALID_ARG;
    for (unsigned i = 0; i < PANEL_PINS; ++i)
        for (unsigned j = 0; j < i; ++j)
            if (pins[i] != UINT32_MAX && pins[i] == pins[j]) return XIAOTAI_ERR_INVALID_ARG;
    if (!c->max_bytes || c->max_bytes & 1) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->controller >= BUS_PORTS) return XIAOTAI_ERR_NOT_FOUND;
    for (unsigned i = 0; i < PANEL_PINS; ++i)
        if (pins[i] != UINT32_MAX && pins[i] >= BUS_PINS) return XIAOTAI_ERR_NOT_FOUND;
    return 0;
}

/* work publishes an immutable strip. collected is given only after the
 * callback returns. The owner alone updates the control and job states. */
static void transfer_task(void *arg)
{
    xiaotai_spi_panel_t *p = arg;
    for (;;) {
        xiaotai_signal_take(&p->work, XIAOTAI_WAIT_FOREVER);
        if (p->stopping) break;
        int err = panel_hw_draw(p);
        p->result = !err || err == XIAOTAI_ERR_TIMEOUT || err == XIAOTAI_ERR_INVALID_RESPONSE
                        ? err : XIAOTAI_FAIL;
        p->done(p->ctx);
        xiaotai_signal_give(&p->collected);
    }
    p->stopped = true; /* final access, including the kernel objects */
    xiaotai_task_exit();
}

static void destroy(xiaotai_spi_panel_t *p)
{
    xiaotai_signal_deinit(&p->irq);
    xiaotai_signal_deinit(&p->collected);
    xiaotai_signal_deinit(&p->work);
    panel_unclaim(p);
    xiaotai_mem_free(p);
}

/* A failed constructor has no public handle. Keep the reservation and ISR
 * context if native rollback also fails, and resume on the next open. */
static _Atomic(xiaotai_spi_panel_t *) rollback[BUS_PORTS];

static void unwind(xiaotai_spi_panel_t *p)
{
    if (panel_hw_close(p, budget_start(UINT32_MAX)))
        atomic_store(&rollback[p->cfg.controller], p);
    else
        destroy(p);
}

int panel_open(const xiaotai_spi_panel_config_t *c, xiaotai_spi_panel_t **out, uint32_t *align)
{
    if (!c || !out || !align || overlap(out, sizeof(*out), align, sizeof(*align)))
        return XIAOTAI_ERR_INVALID_ARG;
    /* Even an undersized configuration supplies its size field. */
    const size_t span = c->struct_size < sizeof(c->struct_size) ? sizeof(c->struct_size) : c->struct_size;
    if (overlap(c, span, out, sizeof(*out)) || overlap(c, span, align, sizeof(*align)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t pins[] = {c->sclk, c->cs, c->dc, c->reset, c->data[0], c->data[1], c->data[2], c->data[3]};
    int err = validate(c, pins);
    if (err) return err;
    xiaotai_spi_panel_t *old = atomic_exchange(&rollback[c->controller], NULL);
    if (old) unwind(old);
    xiaotai_spi_panel_t *p = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*p));
    if (!p) return XIAOTAI_ERR_NO_MEM;
    p->cfg = *c;
    memcpy(p->pins, pins, sizeof(pins));
    atomic_init(&p->stopping, false);
    atomic_init(&p->stopped, false);
    err = panel_hw_check(p);
    if (!err) err = panel_claim(p);
    if (err) goto free_panel;
    err = xiaotai_signal_init(&p->work);
    if (err) goto unclaim;
    err = xiaotai_signal_init(&p->collected);
    if (err) goto free_work;
    err = xiaotai_signal_init(&p->irq);
    if (err) goto free_collected;
    err = panel_hw_open(p);
    if (!err) {
        xiaotai_task_t task;
        const xiaotai_task_config_t cfg = {
            .name = "spi_panel", .entry = transfer_task, .arg = p, .stack_bytes = 4096,
            .stack = XIAOTAI_MEM_INTERNAL, .priority = 5, .core = XIAOTAI_CORE_ANY,
        };
        err = xiaotai_task_create(&cfg, &task);
    }
    if (err) {
        unwind(p);
        return err;
    }
    *out = p;
    *align = 1; /* backends handle unaligned and non-DMA-capable input */
    return 0;

free_collected:
    xiaotai_signal_deinit(&p->collected);
free_work:
    xiaotai_signal_deinit(&p->work);
unclaim:
    panel_unclaim(p);
free_panel:
    xiaotai_mem_free(p);
    return err;
}

int panel_control(xiaotai_spi_panel_t *p, uint32_t op, uint32_t value, uint32_t ms)
{
    bus_budget b = budget_start(ms);
    if (!p || op > XIAOTAI_SPI_PANEL_BRIGHTNESS ||
        value > (op == XIAOTAI_SPI_PANEL_BRIGHTNESS ? 100u : op == XIAOTAI_SPI_PANEL_RESET ? 0u : 1u))
        return XIAOTAI_ERR_INVALID_ARG;
    if (p->state == PANEL_CLOSING || (op != XIAOTAI_SPI_PANEL_RESET && p->state != PANEL_READY &&
        !(p->state == PANEL_ASLEEP && op == XIAOTAI_SPI_PANEL_SLEEP))) return XIAOTAI_ERR_INVALID_STATE;
    if (op == XIAOTAI_SPI_PANEL_BRIGHTNESS && p->cfg.profile != XIAOTAI_SPI_PANEL_CO5300)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (p->job) return XIAOTAI_ERR_BUSY;
    if ((op == XIAOTAI_SPI_PANEL_DISPLAY && p->display == value) ||
        (op == XIAOTAI_SPI_PANEL_SLEEP && (p->state == PANEL_ASLEEP) == value)) return 0;
    if (!ms) return XIAOTAI_ERR_TIMEOUT;
    int err = 0;
    if (op == XIAOTAI_SPI_PANEL_SLEEP && value && p->display)
        err = panel_hw_control(p, XIAOTAI_SPI_PANEL_DISPLAY, 0, b);
    if (!err && !expired(b)) err = panel_hw_control(p, op, value, b);
    if (expired(b)) err = XIAOTAI_ERR_TIMEOUT;
    if (err) p->state = PANEL_NEW;
    else if (op == XIAOTAI_SPI_PANEL_DISPLAY) p->display = value;
    else if (op != XIAOTAI_SPI_PANEL_BRIGHTNESS) {
        p->display = false;
        p->state = op == XIAOTAI_SPI_PANEL_RESET ? PANEL_RESET : value ? PANEL_ASLEEP : PANEL_READY;
    }
    return err;
}

int panel_init(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_cmd_t *cmds, uint32_t count, uint32_t ms)
{
    bus_budget b = budget_start(ms);
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    if (count > UINT16_MAX || (uintptr_t)cmds > UINTPTR_MAX - count * sizeof(*cmds))
        return XIAOTAI_ERR_INVALID_SIZE;
    if (!!count != !!cmds || (!count && p->cfg.profile == XIAOTAI_SPI_PANEL_DCS))
        return XIAOTAI_ERR_INVALID_ARG;
    for (unsigned i = 0; i < count; ++i)
        if (cmds[i].bytes && !cmds[i].params) return XIAOTAI_ERR_INVALID_ARG;
    if (p->state != PANEL_RESET) return XIAOTAI_ERR_INVALID_STATE;
    if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
    p->state = PANEL_NEW;
    int err = panel_hw_init(p, cmds, count, b);
    if (expired(b)) return XIAOTAI_ERR_TIMEOUT;
    if (!err) p->state = PANEL_READY;
    return err;
}

int panel_binding(xiaotai_spi_panel_t *p, void **device, void **io)
{
    if (!p || !device || !io || overlap(device, sizeof(*device), io, sizeof(*io)) ||
        overlap(p, sizeof(*p), device, sizeof(*device)) || overlap(p, sizeof(*p), io, sizeof(*io)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (p->state != PANEL_READY) return XIAOTAI_ERR_INVALID_STATE;
    if (p->job) return XIAOTAI_ERR_BUSY;
    *device = p->device;
    *io = p->io;
    return 0;
}

int panel_submit(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_rect_t *r, const uint8_t *pixels,
                 uint32_t bytes, xiaotai_spi_panel_done_t done, void *ctx)
{
    if (!p || !r || !pixels || !done) return XIAOTAI_ERR_INVALID_ARG;
    const bool swap = p->cfg.flags & XIAOTAI_SPI_PANEL_SWAP_XY;
    const uint32_t w = swap ? p->cfg.height : p->cfg.width, h = swap ? p->cfg.width : p->cfg.height;
    if (!r->width || !r->height || r->x >= w || r->y >= h || r->width > w - r->x || r->height > h - r->y ||
        (p->cfg.profile == XIAOTAI_SPI_PANEL_CO5300 && ((r->x | r->y | r->width | r->height) & 1)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (bytes > p->cfg.max_bytes || bytes != 2ull * r->width * r->height) return XIAOTAI_ERR_INVALID_SIZE;
    if (p->state != PANEL_READY) return XIAOTAI_ERR_INVALID_STATE;
    if (p->job) return XIAOTAI_ERR_BUSY;
    p->area = *r;
    p->pixels = pixels;
    p->done = done;
    p->ctx = ctx;
    p->job = STRIP_ACTIVE;
    xiaotai_signal_give(&p->work);
    return 0;
}

static int collect(xiaotai_spi_panel_t *p, uint32_t ms, int *result)
{
    if (!p->job || (result && p->job == STRIP_CANCELLING)) return XIAOTAI_ERR_INVALID_STATE;
    if (!result) p->job = STRIP_CANCELLING;
    if (!xiaotai_signal_take(&p->collected, ms)) return XIAOTAI_ERR_TIMEOUT;
    if (result) *result = p->result;
    p->job = STRIP_IDLE;
    p->pixels = NULL;
    p->ctx = NULL;
    p->done = NULL;
    return 0;
}

int panel_wait(xiaotai_spi_panel_t *p, uint32_t ms, int *result)
{
    if (!p || !result || overlap(p, sizeof(*p), result, sizeof(*result)) ||
        (p->job && overlap(p->pixels, 2u * p->area.width * p->area.height, result, sizeof(*result))))
        return XIAOTAI_ERR_INVALID_ARG;
    return collect(p, ms, result);
}

int panel_cancel(xiaotai_spi_panel_t *p, uint32_t ms)
{
    return p ? collect(p, ms, NULL) : XIAOTAI_ERR_INVALID_ARG;
}

int panel_close(xiaotai_spi_panel_t *p, uint32_t ms)
{
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    bus_budget b = budget_start(ms);
    p->state = PANEL_CLOSING;
    if (p->job) return XIAOTAI_ERR_BUSY;
    if (!p->stopping) {
        p->stopping = true;
        xiaotai_signal_give(&p->work);
    }
    while (!p->stopped) {
        if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
    }
    if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
    int err = panel_hw_close(p, b);
    if (expired(b)) return XIAOTAI_ERR_TIMEOUT;
    if (err) return err;
    destroy(p);
    return 0;
}
