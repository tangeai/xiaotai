// SPDX-License-Identifier: MIT
#include "lvgl/ui_lvgl_private.h"
#include "host_check.h"
#include <string.h>

/* Async host variant links ui_lvgl_port.c with CONFIG_XIAOTAI_UI_PRESENT_TASK=1
 * and --wrap=xiaotai_task_create so it can inspect the scheduler request. */
#ifdef TEST_FLUSH_AFFINITY
static unsigned workers;

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *, xiaotai_task_t *);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    if (!strcmp(cfg->name, "xt_ui_flush")) {
        const int expected_core = XIAOTAI_UI_TASK_CORE < 0 ? 0 : XIAOTAI_UI_TASK_CORE;
        ASSERT_HOST(cfg->core == expected_core && cfg->priority == 3);
        ++workers;
    }
    return __real_xiaotai_task_create(cfg, task);
}
#endif

typedef struct {
    unsigned x, width, height, rows, count;
    unsigned rotation;
} Coverage;

static int cover(void *ctx, const xiaotai_ui_surface_rect_t *r, const xiaotai_ui_surface_buffer_t *src)
{
    Coverage *c = ctx;
    if (!c->width) return XIAOTAI_UI_SURFACE_OK; /* initial full-screen paint */
    if (c->rotation == 1) {
        /* Each logical strip becomes a column, split at the native row limit. */
        const unsigned parts = (c->width + c->rows - 1U) / c->rows;
        const unsigned y = c->count % parts * c->rows;
        ASSERT_HOST(c->count < 4U * parts && r->x == (3U - c->count / parts) * c->rows);
        ASSERT_HOST(r->width == c->rows && r->y == y);
        ASSERT_HOST(r->height == (c->width - y < c->rows ? c->width - y : c->rows));
    } else {
        ASSERT_HOST(c->count < 4 && r->x == c->x && r->width == c->width && r->height == c->rows);
        ASSERT_HOST(r->y == (c->rotation == 2 ? 3U - c->count : c->count) * c->rows);
        ASSERT_HOST(r->y + r->height <= c->height);
    }
    ++c->count;
    ASSERT_HOST(src->width == r->width && src->height == r->height);
    ASSERT_HOST(src->stride_bytes == r->width * 2U && src->size_bytes == src->stride_bytes * r->height);
    return XIAOTAI_UI_SURFACE_OK;
}

static void refresh(unsigned width, unsigned height, unsigned dirty, unsigned rotation)
{
    Coverage c = {0};
    ui_display_t display = {.surface = {
        .width = width, .height = height, .strip_rows = height / 4U, .rotation = rotation,
        .mode = XIAOTAI_UI_SURFACE_PARTIAL, .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
        .ctx = &c, .ops.present = cover}};
    lv_display_t *root = NULL;
    ASSERT_HOST(ui_lvgl_port_open(&display, &root) == XIAOTAI_OK);
    lv_refr_now(root);
    ui_lvgl_port_settle(root);
    const int32_t x = (width - dirty) / 2U;
    c = (Coverage){x, dirty, height, height / 4U, 0, rotation};
    lv_obj_invalidate_area(lv_display_get_screen_active(root),
                           &(lv_area_t){x, 0, x + (int32_t)dirty - 1, (int32_t)height - 1});
    lv_refr_now(root);
    ui_lvgl_port_settle(root);
    const unsigned parts = rotation == 1 ? (dirty + c.rows - 1U) / c.rows : 1U;
    ASSERT_HOST(c.count == 4U * parts && 4U * c.rows == height);
    /* LVGL's sizing probe resembles a real invalidation of column 0. */
    if (!rotation && dirty == 654) {
        c = (Coverage){0, 1, height, height / 4U, 0, 0};
        lv_obj_invalidate_area(lv_display_get_screen_active(root), &(lv_area_t){0, 0, 0, (int32_t)height - 1});
        lv_refr_now(root);
        ui_lvgl_port_settle(root);
        ASSERT_HOST(c.count == 4);
    }
    ui_lvgl_port_close(&display, root);
}

static void video_strips(void)
{
    ASSERT_HOST(!xiaotai_mutex_init(&g_ui.lock));
    lv_init();
    refresh(800, 480, 654, 0);
    refresh(800, 480, 654, 2);
    refresh(800, 480, 800, 0);
    refresh(480, 800, 400, 0);
    refresh(480, 800, 480, 0);
    refresh(480, 800, 480, 1);
    refresh(480, 320, 480, 0);
    refresh(320, 240, 320, 0);
#ifdef TEST_FLUSH_AFFINITY
    ASSERT_HOST(workers == 6);
#endif
    lv_deinit();
    xiaotai_mutex_deinit(&g_ui.lock);
}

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
    video_strips();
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
