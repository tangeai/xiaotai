// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
#include "xiaotai/port/display.h"
#include "xiaotai/port/touch.h"
#include "integrated_streams.h"
#include "xiaotai_board_gen.h"
#include <string.h>

static const xiaotai_display_control_ops_t *panel_ops(void *ctx)
{
    const xiaotai_display_control_ops_t *io = integrated_part(ctx, XIAOTAI_CHIP_DISPLAY,
        XIAOTAI_DISPLAY_API_VERSION_MAJOR, 2U,
        XIAOTAI_DISPLAY_REGION | XIAOTAI_DISPLAY_BACKLIGHT, sizeof(*io));
    return io && usable_stream(&io->stream, true) && io->set_backlight ? io : NULL;
}

static const xiaotai_touch_ops_t *touch_ops(void *ctx)
{
    const xiaotai_touch_ops_t *io = integrated_part(ctx, XIAOTAI_CHIP_TOUCH,
        XIAOTAI_TOUCH_API_VERSION_MAJOR, 0U,
        XIAOTAI_TOUCH_SINGLE, sizeof(*io));
    return io && io->poll ? io : NULL;
}

static xiaotai_stream_t *panel;

static xiaotai_err_t open_display(void *self, xiaotai_display_handles_t *out)
{
    (void)self;
    if (out) memset(out, 0, sizeof(*out));
    if (panel) return XIAOTAI_OK;
    xiaotai_stream_config_t cfg = {.struct_size = sizeof(cfg), .mode = XIAOTAI_DISPLAY_REGION,
        .format = XIAOTAI_FORMAT_XRGB8888, .width = XT_DISPLAY_WIDTH, .height = XT_DISPLAY_HEIGHT};
    uint32_t alignment;
    return panel_ops(xiaotai_board_selected()->ctx)->stream.open(&cfg, &panel, &alignment);
}

static xiaotai_err_t backlight(void *self, uint8_t percent)
{
    (void)self;
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (!panel) return XIAOTAI_ERR_INVALID_STATE;
    return panel_ops(xiaotai_board_selected()->ctx)->set_backlight(panel, percent);
}

static xiaotai_err_t present(void *self, const xiaotai_rect_t *r, const void *pixels)
{
    (void)self;
    if (!r || !pixels) return XIAOTAI_ERR_INVALID_ARG;
    if (!panel) return XIAOTAI_ERR_INVALID_STATE;
    if (!r->width || !r->height || (uintptr_t)pixels % 4u ||
        r->width > XT_DISPLAY_WIDTH || r->x > XT_DISPLAY_WIDTH - r->width ||
        r->height > XT_DISPLAY_HEIGHT || r->y > XT_DISPLAY_HEIGHT - r->height)
        return XIAOTAI_ERR_INVALID_ARG;
    uint64_t extent = 4ull * r->width * r->height;
    if (extent > UINT32_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    uint32_t bytes = (uint32_t)extent;
    xiaotai_buffer_t info = {.struct_size = sizeof(info), .bytes = bytes, .capacity = bytes,
        .stride = 4u * r->width, .width = r->width, .height = r->height, .x = r->x, .y = r->y};
    const xiaotai_display_ops_t *io = &panel_ops(xiaotai_board_selected()->ctx)->stream;
    xiaotai_job_t *job;
    xiaotai_err_t rc = io->submit(panel, pixels, &info, NULL, NULL, 0, &job);
    if (rc) return rc;
    return integrated_complete(io, job, UINT32_MAX);
}

/* The event queue belongs to the rendering task. Reading one point through
 * the regular HAL touch interface consumes at most one queued event. */
static bool pending;
static xiaotai_touch_sample_t last;

static xiaotai_err_t open_touch(void *self)
{
    (void)self;
    pending = false;
    last = (xiaotai_touch_sample_t){0};
    return XIAOTAI_OK;
}

static xiaotai_err_t read_touch(void *self, xiaotai_touch_point_t *pt, size_t capacity, size_t *count)
{
    (void)self;
    if (!count || (capacity && !pt)) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_touch_sample_t sample = {.struct_size = sizeof(sample)};
    xiaotai_err_t rc = touch_ops(xiaotai_board_selected()->ctx)->poll(0, &sample);
    pending = false;
    if (!rc) {
        if (sample.pressed > 1 || sample.more > 1 || (sample.pressed &&
            (sample.x >= XT_DISPLAY_WIDTH || sample.y >= XT_DISPLAY_HEIGHT)))
            return XIAOTAI_ERR_INVALID_RESPONSE;
        last = sample;
        pending = !!sample.more;
    } else if (rc != XIAOTAI_ERR_TIMEOUT) {
        return rc;
    }
    /* An idle poll does not mean the user lifted their finger. */
    *count = last.pressed && capacity ? 1u : 0u;
    if (*count) *pt = (xiaotai_touch_point_t){.x = (uint16_t)last.x, .y = (uint16_t)last.y};
    return XIAOTAI_OK;
}

bool xt_hal_touch_pending(const xiaotai_touch_t *input)
{
    return input && input->read == read_touch && pending;
}

const xiaotai_touch_t *xiaotai_managed_touch(void *ctx, size_t index)
{
    if (!touch_ops(ctx)) return NULL;
    static const xiaotai_touch_t input = {
        .desc = {.width = XT_DISPLAY_WIDTH, .height = XT_DISPLAY_HEIGHT, .max_points = 1},
        .open = open_touch, .read = read_touch
    };
    return index ? NULL : &input;
}

const xiaotai_display_t *xiaotai_managed_display(void *ctx, size_t index)
{
    if (!panel_ops(ctx)) return NULL;
    static const xiaotai_display_t display = {
        .desc = {.width = XT_DISPLAY_WIDTH, .height = XT_DISPLAY_HEIGHT, .touch = false,
                 .pixel = XIAOTAI_PIXEL_XRGB8888, .render = XIAOTAI_RENDER_PARTIAL,
                 .transfer_pixels = XT_DISPLAY_WIDTH * 40u, .buffer_align = 4,
                 .flags = XIAOTAI_DISPLAY_DIMMABLE},
        .open = open_display, .set_backlight = backlight, .present = present
    };
    return index ? NULL : &display;
}

void xt_hal_panel_close(void)
{
    if (panel && !panel_ops(xiaotai_board_selected()->ctx)->stream.close(panel, UINT32_MAX)) panel = NULL;
}
#endif /* XIAOTAI_HAL_PANEL */
