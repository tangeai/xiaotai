// SPDX-License-Identifier: MIT
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
#include "xiaotai/live_assembly.h"
#include "xiaotai/ui_surface.h"
#include "xiaotai/panel.h"
#include "xiaotai/port/os.h"
#include <stdio.h>

static const xiaotai_display_t *surface;
static const xt_hal_touch_t *pointer;
static xiaotai_task_t renderer;
static int requested;
static uint64_t retry_ms;

int xiaotai_live_render_owner(void) { return surface && xiaotai_task_is_current(&renderer); }
uint64_t xiaotai_live_millis(void) { return xiaotai_time_us() / 1000u; }

static int present(void *ctx, const xiaotai_ui_surface_rect_t *r,
                   const xiaotai_ui_surface_buffer_t *src)
{
    if (ctx != &renderer || !xiaotai_live_render_owner()) return XIAOTAI_UI_SURFACE_ERR_INVALID_STATE;
    if (!r || !src || !src->pixels || src->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 ||
        !r->width || !r->height || r->width != src->width || r->height != src->height ||
        r->x + r->width > surface->desc.width || r->y + r->height > surface->desc.height ||
        (src->stride_bytes && src->stride_bytes != 4u * r->width) ||
        (uint64_t)r->width * r->height * 4u > src->size_bytes)
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    const xiaotai_rect_t rect = {r->x, r->y, r->width, r->height};
    return surface->present(surface->self, &rect, src->pixels) ?
        XIAOTAI_UI_SURFACE_ERR_FAIL : XIAOTAI_UI_SURFACE_OK;
}

xiaotai_err_t xt_hal_poll_touch(xiaotai_live_input_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_live_render_owner()) return XIAOTAI_ERR_INVALID_STATE;
    int x = 0, y = 0, pressed = 0, more = 0;
    if (pointer && pointer->sample(pointer->self, &x, &y, &pressed, &more)) return XIAOTAI_FAIL;
    if (pressed && (x < 0 || y < 0 || x >= surface->desc.width || y >= surface->desc.height))
        return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_live_input_t){.x = pressed ? x : 0, .y = pressed ? y : 0,
        .down = pressed != 0, .keys = more ? XIAOTAI_LIVE_INPUT_MORE : 0};
    return XIAOTAI_OK;
}

static int brightness(int percent, uint64_t now_ms)
{
    if (!xiaotai_live_render_owner()) return XIAOTAI_UI_SURFACE_ERR_INVALID_STATE;
    if (!surface->set_backlight) return XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED;
    if (percent < 5 || percent > 100) return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    if (requested == percent && !retry_ms) return XIAOTAI_UI_SURFACE_OK;
    if (requested == percent && now_ms < retry_ms) return XIAOTAI_UI_SURFACE_ERR_BUSY;
    requested = percent;
    if (surface->set_backlight(surface->self, percent)) {
        if (!retry_ms) fputs("display: backlight unavailable\n", stderr);
        retry_ms = now_ms + 5000;
        return XIAOTAI_UI_SURFACE_ERR_FAIL;
    }
    retry_ms = 0;
    return XIAOTAI_UI_SURFACE_OK;
}

void xt_hal_panel_sync(uint8_t percent, uint64_t now_ms) { (void)brightness(percent, now_ms); }

static int set_backlight(void *ctx, uint8_t percent)
{
    if (ctx != &renderer) return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    return brightness(percent, xiaotai_live_millis());
}

int xt_hal_surface_open(const xt_hal_touch_t *touch, xiaotai_ui_surface_t *out)
{
    const xiaotai_display_t *part = xiaotai_hal_display(0);
    if (!out || !part || surface || !part->open || !part->present || !part->desc.width ||
        !part->desc.height || (touch && !touch->sample) || part->desc.pixel != XIAOTAI_PIXEL_XRGB8888 ||
        xiaotai_task_borrow_current(&renderer) != XIAOTAI_OK || part->open(part->self, NULL)) return -1;
    pointer = touch;
    surface = part;
    requested = -1;
    retry_ms = 0;
    *out = (xiaotai_ui_surface_t){
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(*out),
        .phys_width = part->desc.width, .phys_height = part->desc.height,
        .width = part->desc.width, .height = part->desc.height,
        .strip_rows = part->desc.height < 40 ? part->desc.height : 40,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888, .mode = XIAOTAI_UI_SURFACE_PARTIAL,
        .flags = XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE | (touch ? XIAOTAI_UI_SURFACE_HAS_TOUCH : 0u) |
                 (part->set_backlight ? XIAOTAI_UI_SURFACE_DIMMABLE : 0u),
        .ops = {.present = present, .set_backlight = part->set_backlight ? set_backlight : NULL},
        .ctx = &renderer,
    };
    return 0;
}

int xiaotai_live_surface_open(xiaotai_ui_surface_t *out)
{
    return xt_hal_surface_open(xt_hal_touch(0), out);
}

void xiaotai_live_surface_close(void)
{
    if (!xiaotai_live_render_owner()) return;
    xt_hal_panel_close();
    pointer = NULL;
    surface = NULL;
}
#endif
