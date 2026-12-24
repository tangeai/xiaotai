// SPDX-License-Identifier: MIT
#include "xiaotai/surface.h"
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
#include "xiaotai/panel.h"
#include "xiaotai/port/os.h"

static const xiaotai_display_t *surface;
static xiaotai_task_t renderer;
int xt_surface_owner(void) { return surface && xiaotai_task_is_current(&renderer); }


int xt_surface_open(unsigned *width, unsigned *height)
{
    const xiaotai_display_t *part = xiaotai_hal_display(0);
    if (!width || !height || !part || surface || !part->read_touch ||
        xiaotai_task_borrow_current(&renderer) != XIAOTAI_OK ||
        part->desc.pixel != XIAOTAI_PIXEL_XRGB8888 || part->open(part->self, NULL)) return -1;
    *width = part->desc.width;
    *height = part->desc.height;
    surface = part;
    return 0;
}

void xt_surface_close(void)
{
    if (surface) xt_hal_panel_close();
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
    xiaotai_touch_point_t point;
    size_t n = 0;
    if (!surface || !x || !y || !down || !more ||
        surface->read_touch(surface->self, &point, 1, &n)) return -1;
    if (n) { *x = point.x; *y = point.y; }
    *down = n != 0;
    *more = xt_hal_panel_more();
    return 0;
}

int xt_surface_brightness(int percent)
{
    return surface && surface->set_backlight && percent >= 0 && percent <= 100 ?
        surface->set_backlight(surface->self, (uint8_t)percent) : -1;
}

const char *xt_surface_error(void) { return xt_hal_panel_error(); }
uint64_t xt_surface_millis(void) { return xiaotai_time_us() / 1000u; }
#endif /* XIAOTAI_HAL_PANEL */
