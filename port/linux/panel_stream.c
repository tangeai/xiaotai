// SPDX-License-Identifier: MIT
#include "panel_driver.h"
#include "stream_private.h"

static xiaotai_stream_t screen;

static xiaotai_err_t open_panel(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                                uint32_t *alignment)
{
    if (!cfg || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cfg->endpoint || cfg->mode != XIAOTAI_DISPLAY_REGION || cfg->format != XT_FORMAT_XRGB8888 ||
        cfg->rate_hz || cfg->channels) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!cfg->width || !cfg->height || cfg->width > UINT32_MAX / 4 / cfg->height)
        return XIAOTAI_ERR_INVALID_SIZE;
    if (screen.config.mode) return XIAOTAI_ERR_BUSY;
    if (xt_panel_open(cfg->width, cfg->height)) return XIAOTAI_FAIL;
    return xt_start(&screen, cfg, out, alignment, 4);
}

static xiaotai_err_t submit_region(xiaotai_stream_t *s, const uint8_t *input,
    const xiaotai_buffer_t *r, const uint8_t *ref, uint8_t *output, uint32_t capacity,
    xiaotai_job_t **job)
{
    if (s != &screen || (uintptr_t)input % 4) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t rc = xt_submit_check(s, input, r, ref, output, capacity, job);
    if (rc) return rc;
    if (!r->width || !r->height || r->x >= s->config.width || r->y >= s->config.height ||
        r->width > s->config.width - r->x || r->height > s->config.height - r->y)
        return XIAOTAI_ERR_INVALID_ARG;
    if (r->stride != 4 * r->width || r->bytes != r->stride * r->height)
        return XIAOTAI_ERR_INVALID_SIZE;
    return xt_complete(s, job, xt_panel_present(r->x, r->y, r->width, r->height, input)
                               ? XIAOTAI_FAIL : XIAOTAI_OK);
}

static xiaotai_err_t close_panel(xiaotai_stream_t *s, uint32_t ms)
{
    (void)ms;
    if (s != &screen) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t rc = xt_stop(s);
    if (rc) return rc;
    xt_panel_close();
    *s = (xiaotai_stream_t){0};
    return XIAOTAI_OK;
}

const xiaotai_display_ops_t *xiaotai_port_display(void)
{
    static const xiaotai_display_ops_t ops = {.open = open_panel, .submit = submit_region,
        .wait = xt_wait, .cancel = xt_cancel, .close = close_panel};
    return &ops;
}
