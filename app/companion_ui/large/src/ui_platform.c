// SPDX-License-Identifier: MIT
#include "ui_platform.h"
#include "lvgl.h"
#include <string.h>

_Static_assert(sizeof(lv_color32_t) == 4, "The large panel needs 32-bit pixels");
static struct {
    xiaotai_ui_surface_t surface;
    xiaotai_err_t (*poll)(xiaotai_live_input_t *);
    unsigned width, height;
    int opened, x, y;
    lv_color32_t *draw;
    lv_display_t *display;
    lv_indev_t *touch;
} platform;
static const char *error;

static void fail(const char *message) { error = message; }
const char *ui_platform_error(void) { return error ? error : "surface unavailable"; }

static void flush_display(lv_display_t *driver, const lv_area_t *area, uint8_t *colors)
{
    const xiaotai_ui_surface_rect_t rect = {area->x1, area->y1,
        lv_area_get_width(area), lv_area_get_height(area)};
    const xiaotai_ui_surface_buffer_t src = {
        .pixels = colors, .width = rect.width, .height = rect.height,
        .stride_bytes = rect.width * sizeof(lv_color32_t),
        .size_bytes = rect.width * rect.height * sizeof(lv_color32_t),
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888,
    };
    if (platform.surface.ops.present(platform.surface.ctx, &rect, &src)) fail("display flush failed");
    lv_display_flush_ready(driver);
}

static void read_touch(lv_indev_t *driver, lv_indev_data_t *data)
{
    (void)driver;
    xiaotai_live_input_t sample = {0};
    /* A failed read releases the previous point. A release must keep its
     * coordinates so a final up event cannot turn into a swipe to (0,0). */
    if (platform.poll(&sample) != XIAOTAI_OK) sample = (xiaotai_live_input_t){0};
    if (sample.down) { platform.x = sample.x; platform.y = sample.y; }
    data->point.x = (lv_coord_t)platform.x;
    data->point.y = (lv_coord_t)platform.y;
    data->state = sample.down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->continue_reading = (sample.keys & XIAOTAI_LIVE_INPUT_MORE) != 0;
}

void ui_platform_close(void)
{
    if (platform.touch) lv_indev_delete(platform.touch);
    if (platform.display) lv_display_delete(platform.display);
    xt_surface_free(platform.draw);
    memset(&platform, 0, sizeof(platform));
}

int ui_platform_open(const xiaotai_ui_surface_t *surface, const xiaotai_live_display_t *input)
{
    if (platform.opened) return -1;
    error = NULL;
    if (!surface || !input || surface->version != XIAOTAI_UI_SURFACE_VERSION ||
        surface->size != sizeof(*surface) || !surface->ops.present || surface->rotation ||
        surface->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 ||
        surface->mode != XIAOTAI_UI_SURFACE_PARTIAL || !surface->strip_rows ||
        surface->strip_rows > surface->height || !surface->width ||
        (uint64_t)surface->width * surface->strip_rows * sizeof(lv_color32_t) > UINT32_MAX ||
        ((surface->flags & XIAOTAI_UI_SURFACE_HAS_TOUCH) && !input->poll)) {
        fail("unsupported display surface");
        return -1;
    }
    platform.surface = *surface;
    platform.poll = input->poll;
    platform.width = surface->width;
    platform.height = surface->height;
    size_t draw_count = (size_t)surface->width * surface->strip_rows;
    platform.draw = xt_surface_pixels(draw_count, sizeof(*platform.draw));
    if (!platform.draw) { fail("display buffer allocation failed"); goto failure; }
    platform.display = lv_display_create(platform.width, platform.height);
    if (!platform.display) { fail("LVGL display registration failed"); goto failure; }
    lv_display_set_color_format(platform.display, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(platform.display, platform.draw, NULL,
                           (uint32_t)(draw_count * sizeof(*platform.draw)), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(platform.display, flush_display);
    if (surface->flags & XIAOTAI_UI_SURFACE_HAS_TOUCH) {
        platform.touch = lv_indev_create();
        if (!platform.touch) { fail("LVGL input registration failed"); goto failure; }
        lv_indev_set_type(platform.touch, LV_INDEV_TYPE_POINTER);
        lv_indev_set_display(platform.touch, platform.display);
        /* A stationary sample must not reset accumulated drag distance. */
        lv_indev_set_gesture_min_velocity(platform.touch, 0);
        lv_indev_set_read_cb(platform.touch, read_touch);
    }
    platform.opened = 1;
    return 0;
failure:
    ui_platform_close();
    return -1;
}
