// SPDX-License-Identifier: MIT
#include "ui_platform.h"
#include "lvgl.h"
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(lv_color_t) == 4, "The large panel needs 32-bit pixels");
#define DRAW_ROWS 40
static struct {
    unsigned width, height;
    int opened, x, y;
    lv_color_t *draw_a, *draw_b;
    lv_disp_draw_buf_t draw;
    lv_disp_drv_t display_driver;
    lv_indev_drv_t touch_driver;
    lv_disp_t *display;
    lv_indev_t *touch;
} platform;
static const char *error;

static void fail(const char *message) { error = message; }
const char *ui_platform_error(void) { return error ? error : xt_surface_error(); }

static void flush_display(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *colors)
{
    if (xt_surface_present(area->x1, area->y1, lv_area_get_width(area),
                           lv_area_get_height(area), colors)) fail("display flush failed");
    lv_disp_flush_ready(driver);
}

static void read_touch(lv_indev_drv_t *driver, lv_indev_data_t *data)
{
    (void)driver;
    int pressed = 0, more = 0;
    if (xt_surface_pointer(&platform.x, &platform.y, &pressed, &more)) pressed = more = 0;
    data->point.x = (lv_coord_t)platform.x;
    data->point.y = (lv_coord_t)platform.y;
    data->state = pressed ? LV_INDEV_STATE_PR : LV_INDEV_STATE_REL;
    data->continue_reading = more != 0;
}

void ui_platform_close(void)
{
    if (platform.touch) lv_indev_delete(platform.touch);
    if (platform.display) lv_disp_remove(platform.display);
    /* LVGL 8.3 removes screens/timers but leaves the driver-owned draw context
     * allocated. Release it after the display no longer refers to the driver. */
    if (platform.display_driver.draw_ctx) {
        if (platform.display_driver.draw_ctx_deinit)
            platform.display_driver.draw_ctx_deinit(&platform.display_driver, platform.display_driver.draw_ctx);
        lv_mem_free(platform.display_driver.draw_ctx);
        platform.display_driver.draw_ctx = NULL;
    }
    xt_surface_free(platform.draw_a); xt_surface_free(platform.draw_b);

    memset(&platform, 0, sizeof(platform));
    xt_surface_close();
}

int ui_platform_open(void)
{
    if (platform.opened) return -1;
    error = NULL;
    if (xt_surface_open(&platform.width, &platform.height)) return -1;
    if (!platform.width || !platform.height || platform.width > LV_COORD_MAX ||
        platform.height > LV_COORD_MAX || platform.width > UINT32_MAX / DRAW_ROWS) {
        fail("display dimensions exceed the renderer range");
        goto failure;
    }
    size_t draw_count = (size_t)platform.width * (platform.height < DRAW_ROWS ? platform.height : DRAW_ROWS);
    platform.draw_a = xt_surface_pixels(draw_count, sizeof(*platform.draw_a));
    platform.draw_b = xt_surface_pixels(draw_count, sizeof(*platform.draw_b));
    if (!platform.draw_a || !platform.draw_b) { fail("display buffer allocation failed"); goto failure; }
    lv_disp_draw_buf_init(&platform.draw, platform.draw_a, platform.draw_b, (uint32_t)draw_count);
    lv_disp_drv_init(&platform.display_driver);
    platform.display_driver.hor_res = (lv_coord_t)platform.width;
    platform.display_driver.ver_res = (lv_coord_t)platform.height;
    platform.display_driver.draw_buf = &platform.draw;
    platform.display_driver.flush_cb = flush_display;
    platform.display = lv_disp_drv_register(&platform.display_driver);
    if (!platform.display) { fail("LVGL display registration failed"); goto failure; }
    {
        lv_indev_drv_init(&platform.touch_driver);
        platform.touch_driver.type = LV_INDEV_TYPE_POINTER;
        /* The input backend can repeat coordinates between motion reports.
         * Keep LVGL's distance threshold, but do not reset accumulated drag
         * distance merely because one poll was stationary. */
        platform.touch_driver.gesture_min_velocity = 0;
        platform.touch_driver.read_cb = read_touch;
        platform.touch_driver.disp = platform.display;
        platform.touch = lv_indev_drv_register(&platform.touch_driver);
        if (!platform.touch) { fail("LVGL input registration failed"); goto failure; }
    }
    platform.opened = 1;
    return 0;
failure:
    ui_platform_close();
    return -1;
}
