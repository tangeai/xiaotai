// SPDX-License-Identifier: MIT
#include "panel_driver.h"
#include <errno.h>
#include "stream_private.h"

#if defined(XIAOTAI_PORT_DISPLAY) && XIAOTAI_PORT_DISPLAY
static xiaotai_stream_t screen;

static xiaotai_err_t open_panel(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                                uint32_t *alignment)
{
    if (!cfg || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cfg->endpoint || cfg->mode != XIAOTAI_DISPLAY_REGION || cfg->format != XIAOTAI_FORMAT_XRGB8888 ||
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
    if (r->stride < 4 * r->width || (uint64_t)r->stride * r->height != r->bytes)
        return XIAOTAI_ERR_INVALID_SIZE;
    int err = 0;
    if (r->stride == 4 * r->width) {
        err = xt_panel_present(r->x, r->y, r->width, r->height, input);
    } else {
        for (uint32_t row = 0; row < r->height && !err; ++row)
            err = xt_panel_present(r->x, r->y + row, r->width, 1, input + row * r->stride);
    }
    return xt_complete(s, job, err ? XIAOTAI_FAIL : XIAOTAI_OK);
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

static xiaotai_err_t brightness(xiaotai_stream_t *s, uint32_t percent)
{
    if (s != &screen || percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (!s->config.mode || s->closing) return XIAOTAI_ERR_INVALID_STATE;
    return xt_panel_brightness((int)percent) ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static xiaotai_err_t wait_panel(xiaotai_job_t *job, uint32_t ms,
                                xiaotai_err_t *result, uint32_t *produced)
{
    if (job != &screen.job) return XIAOTAI_ERR_INVALID_ARG;
    return xt_wait(job, ms, result, produced);
}

static xiaotai_err_t cancel_panel(xiaotai_job_t *job, uint32_t ms)
{
    if (job != &screen.job) return XIAOTAI_ERR_INVALID_ARG;
    return xt_cancel(job, ms);
}

const xiaotai_display_control_ops_t xt_linux_display_ops = {
    .stream = {.open = open_panel, .submit = submit_region,
               .wait = wait_panel, .cancel = cancel_panel, .close = close_panel},
    .set_backlight = brightness
};

#endif

#if defined(XIAOTAI_PORT_TOUCH) && XIAOTAI_PORT_TOUCH
static xiaotai_err_t touch_poll(uint32_t endpoint, xiaotai_touch_sample_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->struct_size < sizeof(*out)) return XIAOTAI_ERR_INVALID_SIZE;
    if (endpoint) return XIAOTAI_ERR_NOT_FOUND;
    int x = 0, y = 0, pressed = 0, more = 0;
    int rc = xt_panel_touch(&x, &y, &pressed, &more);
    if (rc == -EAGAIN) return XIAOTAI_ERR_TIMEOUT;
    if (rc) return XIAOTAI_FAIL;
    if (x < 0 || y < 0) return XIAOTAI_ERR_INVALID_RESPONSE;
    *out = (xiaotai_touch_sample_t){.struct_size = out->struct_size,
        .x = (uint32_t)x, .y = (uint32_t)y, .pressed = !!pressed, .more = !!more};
    return XIAOTAI_OK;
}

const xiaotai_touch_ops_t xt_linux_touch_ops = {.poll = touch_poll};
#endif
