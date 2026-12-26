// SPDX-License-Identifier: MIT
/* Pure-value display contracts exercised without a board or theme. */
#include "ui_internal.h"
#if XIAOTAI_UI_LVGL
#include "lvgl/ui_lvgl_private.h"
#endif

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

static ui_display_t display;
static const xiaotai_theme_t theme = {.backend = XIAOTAI_UI_BACKEND_FRAME};
static uint8_t out[4 * 20 * 13];
static unsigned count, bytes;

static int present(void *ctx, const xiaotai_ui_surface_rect_t *rect, const xiaotai_ui_surface_buffer_t *src)
{
    const xiaotai_ui_surface_t *s = ctx;
    const unsigned w = s->rotation & 1U ? s->height : s->width;
    const unsigned h = s->rotation & 1U ? s->width : s->height;
    const unsigned row = bytes * rect->width;
    if (s->mode == XIAOTAI_UI_SURFACE_PARTIAL && s->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_RGB565)
        assert(rect->height <= s->strip_rows);
    assert(src->pixel_format == s->pixel_format && src->width == rect->width && src->height == rect->height);
    assert(src->size_bytes == row * rect->height && (!src->stride_bytes || src->stride_bytes == row));
    assert(rect->x + rect->width <= w && rect->y + rect->height <= h);
    for (unsigned y = 0; y < rect->height; ++y)
        memcpy(out + ((y + rect->y) * w + rect->x) * bytes, (const uint8_t *)src->pixels + y * row, row);
    ++count;
    return 0;
}

static void begin(uint8_t format, uint8_t rotation, unsigned bpp)
{
    memset(&display, 0, sizeof(display));
    display.surface = (xiaotai_ui_surface_t){
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(display.surface),
        .width = 20, .height = 13, .rotation = rotation, .pixel_format = format,
        .mode = XIAOTAI_UI_SURFACE_PARTIAL, .strip_rows = 4, .ctx = &display.surface,
        .ops = {.present = present}};
    memset(out, 0, sizeof(out));
    count = 0;
    bytes = bpp;
}

static void test_frame(uint8_t rotation)
{
    begin(XIAOTAI_UI_SURFACE_PIXEL_XRGB8888, rotation, 4);
    display.theme = &theme;
    display.surface.width = 3;
    display.surface.height = 2;
    const uint8_t orders[4][6] = {{1,2,3,4,5,6}, {4,1,5,2,6,3}, {6,5,4,3,2,1}, {3,6,2,5,1,4}};
    const uint8_t pixels[6][4] = {{1,7,8,9}, {2,7,8,9}, {3,7,8,9}, {4,7,8,9}, {5,7,8,9}, {6,7,8,9}};
    assert(ui_frame_open(&display) == XIAOTAI_OK);
#if XIAOTAI_UI_CAPTURE
    /* Diagnostic capture supports monochrome and RGB565 only. */
    xiaotai_ui_capture_t capture = {0};
    assert(ui_frame_capture(&display, &capture) == XIAOTAI_ERR_NOT_SUPPORTED && !capture.pixels);
#endif
    assert(xiaotai_ui_host_present(&display.host, (const uint8_t *)pixels, 18) == XIAOTAI_ERR_INVALID_SIZE);
    assert(xiaotai_ui_host_present(&display.host, (const uint8_t *)pixels, sizeof(pixels)) == XIAOTAI_OK);
    assert(count == 1 && display.flush_bytes == sizeof(pixels));
    for (unsigned i = 0; i < 6; ++i)
        assert(!memcmp(out + i * 4U, pixels[orders[rotation][i] - 1U], 4));
    ui_frame_close(&display);
}

#if XIAOTAI_UI_LVGL
static void test_narrow_strip(void)
{
    begin(XIAOTAI_UI_SURFACE_PIXEL_RGB565, 0, 2);
    display.surface.flags = XIAOTAI_UI_SURFACE_SWAP_BYTES;
    lv_display_t *root = NULL;
    assert(ui_lvgl_port_open(&display, &root) == XIAOTAI_OK);
    lv_obj_t *screen = lv_display_get_screen_active(root);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x123456), LV_PART_MAIN);
    lv_refr_now(root);
    count = 0;
    memset(out, 0, sizeof out);
    lv_obj_invalidate_area(screen, &(lv_area_t){2, 0, 5, 12});
    lv_refr_now(root);
    assert(count >= 4);
    for (unsigned y = 0; y < 13; ++y) {
        const uint8_t *p = out + (y * 20 + 2) * 2;
        assert(p[0] == 0x11 && p[1] == 0xaa);
    }
    ui_lvgl_port_close(&display, root);
}

static void test_lvgl(uint8_t format, unsigned bpp, uint8_t rotation)
{
    begin(format, rotation, bpp);
    if (!rotation) display.surface.mode = XIAOTAI_UI_SURFACE_FULL;
    lv_display_t *root = NULL;
    assert(ui_lvgl_port_open(&display, &root) == XIAOTAI_OK);
    lv_obj_t *screen = lv_display_get_screen_active(root);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x123456), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);
    lv_refr_now(root);
    assert(count >= (rotation ? 4U : 1U));
    assert(display.flush_bytes == 20U * 13U * bpp);
    uint8_t rgb[20 * 13 * 3];
    uint16_t w, h;
    assert(!xiaotai_ui_host_preview(0, &w, &h, rgb, sizeof(rgb) - 1));
    assert(xiaotai_ui_host_preview(0, &w, &h, rgb, sizeof(rgb)) && w == 20 && h == 13);
    for (unsigned i = 0; i < 20 * 13; ++i) {
        const uint8_t *p = out + bpp * i;
        if (bpp == 2) {
            assert(p[0] == 0xaa && p[1] == 0x11);
        } else {
            assert(p[0] == 0x56 && p[1] == 0x34 && p[2] == 0x12);
            assert(rgb[3 * i] == 0x12 && rgb[3 * i + 1] == 0x34 && rgb[3 * i + 2] == 0x56);
        }
    }
    ui_lvgl_port_close(&display, root);
}
#endif

int main(void)
{
    begin(XIAOTAI_UI_SURFACE_PIXEL_XRGB8888, 0, 4);
    assert(xiaotai_ui_surface_register(&display.surface, NULL, NULL) == XIAOTAI_OK);
    display.surface.width = display.surface.height = UINT16_MAX;
    assert(ui_frame_open(&display) == XIAOTAI_ERR_INVALID_SIZE);
    assert(xiaotai_mutex_init(&g_ui.lock) == XIAOTAI_OK);
    g_ui.initialized = true;
    g_ui.displays = &display;
    g_ui.display_count = 1;
    for (uint8_t i = 0; i < 4; ++i) test_frame(i);
#if XIAOTAI_UI_LVGL
    lv_init();
    test_narrow_strip();
    test_lvgl(XIAOTAI_UI_SURFACE_PIXEL_RGB565, 2, 0);
    test_lvgl(XIAOTAI_UI_SURFACE_PIXEL_RGB888, 3, 1);
    for (uint8_t i = 0; i < 4; ++i) test_lvgl(XIAOTAI_UI_SURFACE_PIXEL_XRGB8888, 4, i);
    lv_deinit();
#endif
    xiaotai_mutex_deinit(&g_ui.lock);
    return 0;
}
