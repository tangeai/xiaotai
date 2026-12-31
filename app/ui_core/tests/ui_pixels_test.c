// SPDX-License-Identifier: MIT
/* Pure-value display contracts exercised without a board or theme. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "ui_internal.h"
#if XIAOTAI_UI_LVGL
#include "lvgl/ui_lvgl_private.h"
#endif

#include <assert.h>
#include <math.h>
#include <stdatomic.h>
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

static xiaotai_err_t read_idle_pointer(void *ctx, xiaotai_ui_pointer_sample_t *out)
{
    (void)ctx;
    *out = (xiaotai_ui_pointer_sample_t){0};
    return XIAOTAI_OK;
}

typedef struct {
    atomic_bool stop;
    atomic_uint injected;
    xiaotai_signal_t ready;
    xiaotai_signal_t done;
} swipe_injector_t;

static void swipe_injector_task(void *arg)
{
    swipe_injector_t *inj = arg;
    xiaotai_signal_give(&inj->ready);
    while (!atomic_load_explicit(&inj->stop, memory_order_acquire)) {
        if (xiaotai_ui_swipe(0, 60, 40, 0, 0, 100) == XIAOTAI_OK) {
            const unsigned n = atomic_fetch_add_explicit(&inj->injected, 1U, memory_order_relaxed) + 1U;
            /* Yield after successful injections so foreground swipes also win
             * scheduling windows on idle multi-core hosts. */
            xiaotai_delay_ms((n & 255U) == 0U ? 1U : 0U);
        }
    }
    xiaotai_signal_give(&inj->done);
    xiaotai_task_exit();
}

static void test_pointer_step_velocity_and_race(void)
{
    begin(XIAOTAI_UI_SURFACE_PIXEL_XRGB8888, 0, 4);
    display.surface.width = 64;
    display.surface.height = 64;
    display.surface.flags = XIAOTAI_UI_SURFACE_HAS_TOUCH;
    display.has_pointer = true;
    display.pointer_ops.read = read_idle_pointer;
    display.theme = &theme;
    display.state = UI_DISPLAY_READY;
    assert(ui_pointer_open(&display) == XIAOTAI_OK);
    ui_power_init(&display, 0);

    /* Deterministic swipe velocity check: (10,20) -> (50,40) in 200ms => vx=200, vy=100. */
    assert(xiaotai_ui_swipe(0, 10, 20, 50, 40, 200) == XIAOTAI_OK);
    ui_pointer_step(&display, 1000U, false);
    assert(display.touch->queued == 1U && display.touch->queue[0].down);
    assert(display.touch->queue[0].x == 10 && display.touch->queue[0].y == 20);
    ui_pointer_step(&display, 1100U, false);
    assert(display.touch->queued == 1U && display.touch->queue[0].down);
    assert(display.touch->queue[0].x == 30 && display.touch->queue[0].y == 30);
    ui_pointer_step(&display, 1200U, false);
    assert(display.touch->queued == 1U && !display.touch->queue[0].down);
    assert(display.touch->queue[0].x == 50 && display.touch->queue[0].y == 40);
    assert(fabsf(display.touch->queue[0].vx - 200.0f) < 0.01f);
    assert(fabsf(display.touch->queue[0].vy - 100.0f) < 0.01f);

    /* Concurrent injection race check: background injector submits (60,40)->(0,0)/100ms
     * (vx=-600, vy=-400) while foreground submits (0,0)->(60,40)/200ms (vx=+300, vy=+200).
     * Each completed gesture's velocity must match its own endpoint without data race. */
    swipe_injector_t inj = {0};
    atomic_init(&inj.stop, false);
    atomic_init(&inj.injected, 0U);
    assert(xiaotai_signal_init(&inj.ready) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&inj.done) == XIAOTAI_OK);
    xiaotai_task_t handle;
    const xiaotai_task_config_t cfg = {
        .name = "ui_inj_race", .entry = swipe_injector_task, .arg = &inj,
        .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 2U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &handle) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&inj.ready, 5000U));

    enum { MIN_ROUNDS = 6000U, MAX_ROUNDS = 60000U };
    uint32_t tick = 2000U;
    unsigned forward_done = 0, reverse_done = 0;
    for (unsigned round = 0; round < MAX_ROUNDS; ++round) {
        if (round >= MIN_ROUNDS && forward_done > 0U && reverse_done > 0U) break;
        const bool yield_for_reverse = reverse_done == 0U &&
            ((round >= MIN_ROUNDS && (round & 15U) == 15U) || (round & 255U) == 255U);
        if (yield_for_reverse) {
            /* Under heavy load the background injector can be starved; leave the
             * slot idle briefly so it can race a reverse swipe in. */
            xiaotai_delay_ms(1U);
        } else {
            (void)xiaotai_ui_swipe(0, 0, 0, 60, 40, 200);
        }
        ui_pointer_step(&display, tick, false);
        tick += 250U;
        ui_pointer_step(&display, tick, false);
        if (display.touch->queued == 1U && !display.touch->queue[0].down) {
            const ui_contact_t *c = &display.touch->queue[0];
            if (c->x == 60 && c->y == 40) {
                assert(fabsf(c->vx - 300.0f) < 0.01f && fabsf(c->vy - 200.0f) < 0.01f);
                ++forward_done;
            } else if (c->x == 0 && c->y == 0) {
                assert(fabsf(c->vx - (-600.0f)) < 0.01f && fabsf(c->vy - (-400.0f)) < 0.01f);
                ++reverse_done;
            } else {
                assert(false);
            }
        }
        tick += 10U;
    }
    atomic_store_explicit(&inj.stop, true, memory_order_release);
    assert(xiaotai_signal_take(&inj.done, 5000U));
    xiaotai_signal_deinit(&inj.done);
    xiaotai_signal_deinit(&inj.ready);
    assert(forward_done > 0U && reverse_done > 0U);
    assert(atomic_load_explicit(&inj.injected, memory_order_acquire) >= reverse_done);
    ui_pointer_close(&display);
}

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
    test_pointer_step_velocity_and_race();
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
