// SPDX-License-Identifier: MIT
#include "xiaotai/panel.h"
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
#include "xiaotai/port/panel.h"
#include "xiaotai_board_gen.h"
#include <string.h>

static xiaotai_stream_t *panel;

static xiaotai_err_t open_display(void *self, xiaotai_display_handles_t *out)
{
    (void)self;
    if (out) memset(out, 0, sizeof(*out));
    xiaotai_stream_config_t cfg = {.struct_size = sizeof(cfg), .mode = XIAOTAI_DISPLAY_REGION,
        .format = XT_FORMAT_XRGB8888, .width = XT_DISPLAY_WIDTH, .height = XT_DISPLAY_HEIGHT};
    uint32_t alignment;
    return xiaotai_port_display()->open(&cfg, &panel, &alignment);
}

static xiaotai_err_t backlight(void *self, uint8_t percent)
{
    (void)self;
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    return xt_panel_brightness(percent);
}

static xiaotai_err_t present(void *self, const xiaotai_rect_t *r, const void *pixels)
{
    (void)self;
    if (!r || !pixels) return XIAOTAI_ERR_INVALID_ARG;
    if (!panel) return XIAOTAI_ERR_INVALID_STATE;
    if (r->width > XT_DISPLAY_WIDTH || r->height > XT_DISPLAY_HEIGHT)
        return XIAOTAI_ERR_INVALID_ARG;
    uint32_t bytes = 4u * r->width * r->height;
    xiaotai_buffer_t info = {.struct_size = sizeof(info), .bytes = bytes, .capacity = bytes,
        .stride = 4u * r->width, .width = r->width, .height = r->height, .x = r->x, .y = r->y};
    const xiaotai_display_ops_t *io = xiaotai_port_display();
    xiaotai_job_t *job;
    xiaotai_err_t rc = io->submit(panel, pixels, &info, NULL, NULL, 0, &job);
    if (rc) return rc;
    xiaotai_err_t result;
    uint32_t produced;
    rc = io->wait(job, UINT32_MAX, &result, &produced);
    return rc ? rc : result;
}

static int sample(void *self, int *x, int *y, int *down, int *more)
{
    (void)self;
    return xt_panel_touch(x, y, down, more);
}

const xt_hal_touch_t *xt_hal_touch(size_t index)
{
    static const xt_hal_touch_t input = {.sample = sample};
    return index ? NULL : &input;
}

/* Compatibility with existing display consumers. The rendering service
 * selects its own input source and does not require this callback. */
static xiaotai_err_t read_touch(void *self, xiaotai_touch_point_t *pt, size_t capacity, size_t *count)
{
    (void)self;
    if (!count || (capacity && !pt)) return XIAOTAI_ERR_INVALID_ARG;
    *count = 0;
    const xt_hal_touch_t *input = xt_hal_touch(0);
    int x, y, pressed, more;
    if (!input || input->sample(input->self, &x, &y, &pressed, &more)) return XIAOTAI_FAIL;
    if (pressed && capacity) {
        pt->x = (uint16_t)x;
        pt->y = (uint16_t)y;
        *count = 1;
    }
    return XIAOTAI_OK;
}

const xiaotai_display_t *xt_hal_panel(void *ctx, size_t index)
{
    (void)ctx;
    static const xiaotai_display_t display = {
        .desc = {.width = XT_DISPLAY_WIDTH, .height = XT_DISPLAY_HEIGHT, .touch = true,
                 .pixel = XIAOTAI_PIXEL_XRGB8888, .render = XIAOTAI_RENDER_PARTIAL,
                 .transfer_pixels = XT_DISPLAY_WIDTH * 40u, .flags = XIAOTAI_DISPLAY_DIMMABLE},
        .open = open_display, .set_backlight = backlight, .present = present,
        .read_touch = read_touch
    };
    return index ? NULL : &display;
}

const char *xt_hal_panel_error(void) { return xt_panel_error(); }
void xt_hal_panel_close(void)
{
    if (panel && !xiaotai_port_display()->close(panel, UINT32_MAX)) panel = NULL;
}
#endif /* XIAOTAI_HAL_PANEL */
