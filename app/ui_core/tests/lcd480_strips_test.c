// SPDX-License-Identifier: MIT
#include "lvgl/ui_lvgl_private.h"
#include <assert.h>

static uint32_t padded[] = {1, 2, 99, 3, 4, 99};
static unsigned calls;

static int record(void *ctx, const xiaotai_ui_surface_rect_t *r, const xiaotai_ui_surface_buffer_t *s)
{
    (void)ctx;
    assert(r->height == 1 && r->y == 4 + calls && r->width == 2);
    assert(s->stride_bytes == 8 && s->size_bytes == 8);
    const uint32_t *row = s->pixels;
    assert(row[0] == 1 + 2 * calls && row[1] == 2 + 2 * calls);
    ++calls;
    return XIAOTAI_UI_SURFACE_OK;
}

static int packed(void *ctx, const xiaotai_ui_surface_rect_t *r, const xiaotai_ui_surface_buffer_t *s)
{
    (void)ctx;
    assert(r->height == 2 && r->width == 2 && s->pixels == padded);
    assert(!s->stride_bytes || s->stride_bytes == s->size_bytes / 2);
    ++calls;
    return XIAOTAI_UI_SURFACE_OK;
}

int main(void)
{
    xiaotai_ui_surface_t d = {.width = 720, .height = 720, .strip_rows = 2,
        .mode = XIAOTAI_UI_SURFACE_PARTIAL, .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888,
        .ops.present = record};
    const xiaotai_ui_surface_rect_t r = {3, 4, 2, 2};
    xiaotai_ui_surface_buffer_t b = {.pixels = padded, .width = 2, .height = 2,
        .stride_bytes = 12, .size_bytes = sizeof padded, .pixel_format = d.pixel_format};
    assert(ui_lvgl_present_strip(&d, &r, &b) == XIAOTAI_UI_SURFACE_OK && calls == 2);
    b.size_bytes--;
    assert(ui_lvgl_present_strip(&d, &r, &b) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    b.size_bytes = UINT32_MAX;
    const uint32_t bad[] = {4, 9, UINT32_MAX - 3};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        b.stride_bytes = bad[i];
        assert(ui_lvgl_present_strip(&d, &r, &b) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    }
    b.stride_bytes = 0;
    b.pixels = (uint8_t *)padded + 1;
    assert(ui_lvgl_present_strip(&d, &r, &b) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    b.pixels = padded;
    d.strip_rows = 1;
    assert(ui_lvgl_present_strip(&d, &r, &b) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    d.strip_rows = 2;
    d.pixel_format = b.pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565;
    b.stride_bytes = 6;
    assert(ui_lvgl_present_strip(&d, &r, &b) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    assert(calls == 2);
    d.ops.present = packed;
    b.stride_bytes = 0;
    b.size_bytes = 8;
    assert(!ui_lvgl_present_strip(&d, &r, &b) && calls == 3);
    b.stride_bytes = 4;
    assert(!ui_lvgl_present_strip(&d, &r, &b) && calls == 4);
    b.stride_bytes = 0;
    d.pixel_format = b.pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888;
    b.size_bytes = 16;
    assert(!ui_lvgl_present_strip(&d, &r, &b) && calls == 5);
    b.reserved[1] = 1;
    assert(ui_lvgl_present_strip(&d, &r, &b) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG && calls == 5);
    return 0;
}
