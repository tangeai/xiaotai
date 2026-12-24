// SPDX-License-Identifier: MIT
#include "xiaotai/surface.h"
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
#include "xiaotai/panel.h"
#include "xiaotai/port/os.h"
#include <stdio.h>

static const xiaotai_display_t *surface;
static const xt_hal_touch_t *pointer;
static xiaotai_task_t renderer;
static int requested;
static uint64_t retry_ms;
int xt_surface_owner(void) { return surface && xiaotai_task_is_current(&renderer); }

int xt_surface_open(unsigned *width, unsigned *height)
{
    return xt_hal_surface_open(xt_hal_touch(0), width, height);
}

int xt_hal_surface_open(const xt_hal_touch_t *touch, unsigned *width, unsigned *height)
{
    const xiaotai_display_t *part = xiaotai_hal_display(0);
    if (!width || !height || !part || surface || !part->open || !part->present ||
        (touch && !touch->sample) || part->desc.pixel != XIAOTAI_PIXEL_XRGB8888 ||
        xiaotai_task_borrow_current(&renderer) != XIAOTAI_OK || part->open(part->self, NULL)) return -1;
    pointer = touch;
    *width = part->desc.width;
    *height = part->desc.height;
    surface = part;
    requested = -1;
    retry_ms = 0;
    return 0;
}

void xt_surface_close(void)
{
    if (surface) xt_hal_panel_close();
    pointer = NULL;
    surface = NULL;
}

int xt_surface_present(int x, int y, int width, int height, const void *pixels)
{
    if (!surface || !pixels || x < 0 || y < 0 || width <= 0 || height <= 0 ||
        width > surface->desc.width - x || height > surface->desc.height - y) return -1;
    const xiaotai_rect_t rect = {x, y, width, height};
    return surface->present(surface->self, &rect, pixels);
}

int xt_surface_pointer(int *x, int *y, int *down, int *more)
{
    if (!down || !more) return -1;
    /* An absent or failed input must not leave a stale press in the UI. */
    *down = *more = 0;
    if (!surface || !x || !y) return -1;
    if (!pointer) return 0;
    int px = 0, py = 0, pressed = 0, pending = 0;
    if (pointer->sample(pointer->self, &px, &py, &pressed, &pending)) return -1;
    if (pressed) { *x = px; *y = py; }
    *down = pressed != 0;
    *more = pending != 0;
    return 0;
}

void xt_hal_panel_sync(uint8_t percent, uint64_t now_ms)
{
    if (!xt_surface_owner() || !surface->set_backlight || percent > 100) return;
    if (requested == percent && (!retry_ms || now_ms < retry_ms)) return;
    requested = percent;
    if (surface->set_backlight(surface->self, percent)) {
        if (!retry_ms) fputs("display: backlight unavailable\n", stderr);
        retry_ms = now_ms + 5000;
    } else {
        retry_ms = 0;
    }
}

const char *xt_surface_error(void) { return xt_hal_panel_error(); }
uint64_t xt_surface_millis(void) { return xiaotai_time_us() / 1000u; }
#endif /* XIAOTAI_HAL_PANEL */
