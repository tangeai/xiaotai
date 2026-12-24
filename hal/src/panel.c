// SPDX-License-Identifier: MIT
#include "xiaotai/panel.h"
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
#include "xiaotai/port/panel.h"
#include "xiaotai_board_gen.h"
#include <string.h>

static xiaotai_err_t open_display(void *self, xiaotai_display_handles_t *out)
{
    (void)self;
    if (out) memset(out, 0, sizeof(*out));
    return xt_panel_open(XT_DISPLAY_WIDTH, XT_DISPLAY_HEIGHT);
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
    return xt_panel_present(r->x, r->y, r->width, r->height, pixels);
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
void xt_hal_panel_close(void) { xt_panel_close(); }
#endif /* XIAOTAI_HAL_PANEL */
