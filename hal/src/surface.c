// SPDX-License-Identifier: MIT
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
#include "xiaotai/live_assembly.h"
#include "xiaotai/ui_surface.h"
#include "panel_adapter.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/log.h"

enum { MAX_STRIP_ROWS = 40 };
static const xiaotai_display_t *surface;
static const xiaotai_touch_t *pointer;
static xiaotai_task_t renderer;
static int requested;
static uint64_t retry_ms;

static bool owns_surface(void) { return surface && xiaotai_task_is_current(&renderer); }

static int present(void *ctx, const xiaotai_ui_surface_rect_t *r,
                   const xiaotai_ui_surface_buffer_t *src)
{
    if (ctx != &renderer || !owns_surface()) return XIAOTAI_UI_SURFACE_ERR_INVALID_STATE;
    if (!r || !src || !src->pixels || src->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 ||
        !r->width || !r->height || r->width != src->width || r->height != src->height ||
        r->x + r->width > surface->desc.width || r->y + r->height > surface->desc.height ||
        r->height > MAX_STRIP_ROWS)
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    const uint32_t packed = 4u * r->width;
    const uint32_t stride = src->stride_bytes ? src->stride_bytes : packed;
    /* Reject all misaligned rows before presenting the first one. */
    if ((uintptr_t)src->pixels % 4u || stride % 4u || stride < packed ||
        (uint64_t)stride * r->height > src->size_bytes)
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    /* The HAL accepts packed regions. Send a padded buffer one row at a
     * time so row padding is never drawn or copied into the next line. */
    xiaotai_rect_t rect = {r->x, r->y, r->width, stride == packed ? r->height : 1};
    for (unsigned y = 0; y < r->height; y += rect.height) {
        rect.y = (uint16_t)(r->y + y);
        const uint8_t *pixels = (const uint8_t *)src->pixels + (size_t)y * stride;
        xiaotai_err_t err = surface->present(surface->self, &rect, pixels);
        if (err == XIAOTAI_ERR_BUSY) return XIAOTAI_UI_SURFACE_ERR_BUSY;
        if (err) return XIAOTAI_UI_SURFACE_ERR_FAIL;
    }
    return XIAOTAI_UI_SURFACE_OK;
}

xiaotai_err_t xt_hal_poll_touch(xiaotai_live_input_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (!owns_surface()) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_touch_point_t point = {0};
    size_t count = 0;
    if (pointer && pointer->read(pointer->self, &point, 1, &count)) return XIAOTAI_FAIL;
    if (count > 1 || (count && (point.x >= surface->desc.width || point.y >= surface->desc.height)))
        return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_live_input_t){.x = count ? point.x : 0, .y = count ? point.y : 0,
        .down = count != 0, .keys = xt_hal_touch_pending(pointer) ? XIAOTAI_LIVE_INPUT_MORE : 0};
    return XIAOTAI_OK;
}

static int brightness(int percent, uint64_t now_ms)
{
    if (!owns_surface()) return XIAOTAI_UI_SURFACE_ERR_INVALID_STATE;
    if (!surface->set_backlight) return XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED;
    if (percent < 0 || percent > 100) return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    if (requested == percent && !retry_ms) return XIAOTAI_UI_SURFACE_OK;
    if (requested == percent && now_ms < retry_ms) return XIAOTAI_UI_SURFACE_ERR_BUSY;
    requested = percent;
    if (surface->set_backlight(surface->self, percent)) {
        if (!retry_ms) XIAOTAI_LOGW("display", "backlight unavailable");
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
    return brightness(percent, xiaotai_time_us() / 1000u);
}

int xt_hal_surface_open(const xiaotai_touch_t *touch, xiaotai_ui_surface_t *out)
{
    const xiaotai_display_t *part = xiaotai_hal_display(0);
    if (!out || !part || surface || !part->open || !part->present || !part->desc.width ||
        !part->desc.height || (touch && (!touch->open || !touch->read)) || part->desc.pixel != XIAOTAI_PIXEL_XRGB8888 ||
        xiaotai_task_borrow_current(&renderer) != XIAOTAI_OK || part->open(part->self, NULL)) return -1;
    if (touch && touch->open(touch->self)) {
        xt_hal_panel_close();
        return -1;
    }
    pointer = touch;
    surface = part;
    requested = -1;
    retry_ms = 0;
    *out = (xiaotai_ui_surface_t){
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(*out),
        .phys_width = part->desc.width, .phys_height = part->desc.height,
        .width = part->desc.width, .height = part->desc.height,
        .buffer_align = part->desc.buffer_align, .transfer_pixels = part->desc.transfer_pixels,
        .strip_rows = part->desc.height < MAX_STRIP_ROWS ? part->desc.height : MAX_STRIP_ROWS,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888, .mode = XIAOTAI_UI_SURFACE_PARTIAL,
        .flags = XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE | (touch ? XIAOTAI_UI_SURFACE_HAS_TOUCH : 0u) |
                 (part->set_backlight ? XIAOTAI_UI_SURFACE_DIMMABLE : 0u),
        .ops = {.present = present, .set_backlight = part->set_backlight ? set_backlight : NULL},
        .ctx = &renderer,
    };
    return 0;
}

int xiaotai_live_surface_size(uint16_t *width, uint16_t *height)
{
    const xiaotai_display_t *display = xiaotai_hal_display(0);
    if (!width || !height || !display || !display->desc.width || !display->desc.height)
        return -1;
    *width = display->desc.width;
    *height = display->desc.height;
    return 0;
}

int xiaotai_live_surface_open(xiaotai_ui_surface_t *out)
{
    return xt_hal_surface_open(xiaotai_hal_touch(0), out);
}

void xiaotai_live_surface_close(void)
{
    if (!owns_surface()) return;
    if (pointer && pointer->close) (void)pointer->close(pointer->self);
    xt_hal_panel_close();
    pointer = NULL;
    surface = NULL;
}
#endif
