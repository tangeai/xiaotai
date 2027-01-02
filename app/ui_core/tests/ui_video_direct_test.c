// SPDX-License-Identifier: MIT
/* A real partial display. Count panel pixels independently of pending/paint,
 * and change eligibility from the surface fence, before the presenter runs. */
#include "ui_internal.h"
#include "lvgl.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

static xiaotai_signal_t done;
#if XIAOTAI_UI_PRESENT_TASK
static xiaotai_signal_t blocked, release_strip;
static bool hold;
#endif
static lv_obj_t *image;
static uint32_t now, pixels, direct, placements, paints, fences, seq, painted;
static bool available, exclusive, withdraw, mismatched, stage_cover, stage_status;
static unsigned generation = 1;
static void submit(xiaotai_view_t *view);
static xiaotai_err_t result, tried;
static int drain_result;
static uint16_t data;
static xiaotai_live_video_frame_t frame = {
    .pixels = (const uint8_t *)&data, .width = 1, .height = 1, .stride_bytes = 2, .size = 2, .sequence = 1,
};

static int present(void *ctx, const xiaotai_ui_surface_rect_t *rect, const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    CHECK(src->pixels);
#if XIAOTAI_UI_PRESENT_TASK
    if (hold && rect->x == 48) {
        xiaotai_signal_give(&blocked);
        CHECK(xiaotai_signal_take(&release_strip, 3000));
        return XIAOTAI_UI_SURFACE_OK;
    }
#endif
    pixels += rect->width * rect->height;
    return XIAOTAI_UI_SURFACE_OK;
}

static int flush(void *ctx, uint32_t timeout)
{
    (void)ctx;
    CHECK(timeout);
    ++fences;
    if (withdraw) exclusive = withdraw = false;
    if (stage_status) {
        stage_status = false;
        submit(&(xiaotai_view_t){.kind = XIAOTAI_VIEW_CALL, .flags = XIAOTAI_VIEW_VIDEO, .status = "muted"});
    }
    if (stage_cover) {
        stage_cover = false;
        /* The owner must be able to take video_lock during drain. Reinstall
         * the same source without retiring it, then stage an overlay. */
        submit(NULL);
        submit(&(xiaotai_view_t){.kind = XIAOTAI_VIEW_NOTICE, .id = "new", .layer = XIAOTAI_LAYER_OVERLAY});
    }
    int status = drain_result;
    drain_result = 0;
    return status;
}

static bool query(void *state, xiaotai_ui_surface_rect_t *out)
{
    CHECK(state == image);
    *out = (xiaotai_ui_surface_rect_t){0, 0, mismatched ? 39 : 40, 32};
    return exclusive;
}

static xiaotai_err_t show(void *ctx, const xiaotai_live_video_frame_t *src,
                          const xiaotai_ui_surface_rect_t *area, uint16_t bg)
{
    CHECK(ctx == &data && !src->token && src->sequence == seq && bg == 0x10a3);
    CHECK(fences && !area->x && !area->y && area->width == 40 && area->height == 32);
    CHECK(xiaotai_ui_video_try_present(0, src, bg) == XIAOTAI_ERR_INVALID_STATE);
    ++direct;
    return result;
}

static bool pending(void *ctx)
{
    (void)ctx;
    if (!available) return false;
    available = false;
    frame.sequence = ++seq;
    fences = 0;
    frame.token = &data;
    CHECK(xiaotai_ui_video_try_present(0, &frame, 0) == XIAOTAI_ERR_INVALID_ARG);
    frame.token = NULL;
    tried = xiaotai_ui_video_try_present(0, &frame, 0x10a3);
#if XIAOTAI_UI_PRESENT_TASK
    if (hold) xiaotai_signal_give(&release_strip);
#endif
    CHECK(xiaotai_ui_video_try_present(0, &frame, 0) == XIAOTAI_ERR_INVALID_STATE);
    return true;
}

static bool paint(void *ctx, const xiaotai_ui_draw_target_t *target, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    (void)ctx; (void)x; (void)y;
    CHECK(w && h && target->pixels);
    painted = seq;
    ++paints;
    return true;
}

static bool place(void *ctx, uint16_t x, uint16_t y, uint16_t w, uint16_t h, xiaotai_ui_surface_rect_t *out)
{
    (void)ctx;
    *out = (xiaotai_ui_surface_rect_t){x, y, w, h};
    ++placements;
    return true;
}

static int match(const xiaotai_ui_surface_t *s) { return s->width == 64; }

static xiaotai_err_t start(const xiaotai_ui_host_t *host, void **state)
{
    static const uint8_t blank[5 * 32];
    static const lv_image_dsc_t src = {.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A1,
        .w = 40, .h = 32, .stride = 5}, .data = blank, .data_size = sizeof blank};
    image = lv_image_create(lv_display_get_screen_active(xiaotai_ui_host_root(host)));
    CHECK(image);
    lv_image_set_src(image, &src);
    lv_obj_set_size(image, 40, 32);
    lv_obj_update_layout(image);
    *state = image;
    CHECK(!xiaotai_ui_host_exclusive_video_rect(host, query));
    return xiaotai_ui_host_video_region(host, image);
}

static void render(void *state, const xiaotai_ui_scene_t *scene) { (void)state; (void)scene; }

static xiaotai_err_t init(void)
{
    static const xiaotai_theme_t theme = {
        .name = "video", .backend = XIAOTAI_UI_BACKEND_LVGL, .match = match, .start = start, .render = render,
    };
    return xiaotai_ui_theme_register(&theme);
}

static void stage(void *arg)
{
    if (arg) xiaotai_view_show(arg);
    else {
        const xiaotai_ui_video_source_t source = {.pending = pending, .paint = paint, .placement = place};
        CHECK(!xiaotai_ui_video_set(0, &source, generation));
    }
    xiaotai_signal_give(&done);
}

static void submit(xiaotai_view_t *view)
{
    CHECK(!xiaotai_run(stage, view));
    CHECK(xiaotai_signal_take(&done, 3000));
}

static void step(bool next)
{
    pixels = paints = placements = direct = 0;
    available = next;
    now += 20;
    ui_driver_step(ui_display_at(0), now);
}

static void success(void)
{
    step(true);
    CHECK(tried == XIAOTAI_OK && direct == 1 && !placements && !pixels && !paints);
}

static void cover(uint8_t layer)
{
    xiaotai_view_t v = {.kind = XIAOTAI_VIEW_NOTICE, .id = "cover", .layer = layer, .text = "test"};
    submit(&v);
    step(false);
    CHECK(pixels == 64 * 48 && paints && painted == seq);
    step(true);
    CHECK(!direct && placements && painted == seq);
    v.flags = XIAOTAI_VIEW_DISMISS;
    submit(&v);
    step(false);
    success();
}

static void exercise(void)
{
    success();
#if XIAOTAI_UI_PRESENT_TASK
    /* Leave one real strip borrowed by the worker. Only returning from
     * try_present releases it, so a recursive refresh would deadlock. */
    CHECK(!xiaotai_signal_init(&blocked) && !xiaotai_signal_init(&release_strip));
    hold = true;
    ui_lvgl_enter(ui_display_at(0));
    lv_obj_invalidate_area(lv_screen_active(), &(lv_area_t){48, 0, 55, 3});
    lv_refr_now(ui_display_at(0)->host.root);
    ui_lvgl_leave(ui_display_at(0));
    CHECK(xiaotai_signal_take(&blocked, 3000));
    step(true);
    hold = false;
    CHECK(tried == XIAOTAI_ERR_TIMEOUT && !direct && placements && paints && pixels == 64 * 48);
    xiaotai_signal_deinit(&blocked);
    xiaotai_signal_deinit(&release_strip);
    success();
#endif
    const xiaotai_err_t errors[] = {XIAOTAI_ERR_BUSY, XIAOTAI_ERR_TIMEOUT, XIAOTAI_ERR_NOT_SUPPORTED, XIAOTAI_FAIL};
    for (size_t i = 0; i < sizeof errors / sizeof *errors; ++i) {
        result = errors[i];
        step(true);
        CHECK(tried == result && direct == 1 && placements && paints && painted == seq && pixels == 64 * 48);
        result = XIAOTAI_OK;
        success();
    }
    withdraw = true;
    step(true);
    CHECK(!direct && placements && painted == seq && pixels == 64 * 48);
    exclusive = true;
    success();
    drain_result = XIAOTAI_UI_SURFACE_ERR_TIMEOUT;
    step(true);
    CHECK(tried == XIAOTAI_ERR_TIMEOUT && !direct && placements && painted == seq && pixels == 64 * 48);
    success();
    mismatched = true;
    step(false);
    CHECK(pixels == 64 * 48 && paints);
    mismatched = false;
    success();
    /* Same-page controls can publish a status update during the fence. */
    stage_status = true;
    success();
    CHECK(!stage_status);
    step(false);
    CHECK(!pixels);
    stage_cover = true;
    step(true);
    CHECK(!direct && paints && pixels == 64 * 48 && !stage_cover);
    step(true);
    CHECK(!direct && ui_display_at(0)->scene.overlay.present);
    submit(&(xiaotai_view_t){.kind = XIAOTAI_VIEW_NOTICE, .id = "new", .layer = XIAOTAI_LAYER_OVERLAY,
                             .flags = XIAOTAI_VIEW_DISMISS});
    step(false);
    success();
    ++generation;
    submit(NULL);
    step(false);
    CHECK(pixels == 64 * 48 && !direct);
    success();
    lv_obj_set_x(image, 2);
    lv_obj_update_layout(image);
    step(false);
    CHECK(pixels == 64 * 48 && !direct);
    lv_obj_set_x(image, 0);
    lv_obj_update_layout(image);
    step(false);
    success();
    CHECK(!xiaotai_ui_host_defer_refresh(&ui_display_at(0)->host, image, true));
    step(true);
    CHECK(!direct && !pixels && !paints);
    CHECK(!xiaotai_ui_host_defer_refresh(&ui_display_at(0)->host, image, false));
    step(false);
    CHECK(pixels == 64 * 48 && paints);
    success();
    CHECK(!xiaotai_ui_sleep(0));
    step(true);
    CHECK(!direct && !pixels && !paints);
    CHECK(!xiaotai_ui_wake(0));
    step(false);
    CHECK(pixels == 64 * 48 && paints);
    success();
    cover(XIAOTAI_LAYER_TOAST);
    cover(XIAOTAI_LAYER_OVERLAY);
#if XIAOTAI_UI_CAPTURE
    ui_display_t *d = ui_display_at(0);
    ui_lvgl_enter(d);
    xiaotai_ui_capture_t cap = {0};
    CHECK(!ui_lvgl_capture(d, NULL, &cap) && paints && painted == seq);
    xiaotai_ui_capture_free(&cap);
    ui_lvgl_leave(d);
    step(true);
    CHECK(!direct && pixels == 64 * 48);
    success();
#endif
    submit(&(xiaotai_view_t){.id = "next", .kind = XIAOTAI_VIEW_NOTICE});
    step(false);
    CHECK(!direct && pixels == 64 * 48);
}

static void run(bool enabled)
{
    const xiaotai_ui_surface_t desc = {
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(desc), .width = 64, .height = 48,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565, .strip_rows = 8,
        .mode = XIAOTAI_UI_SURFACE_PARTIAL, .ops = {.present = present, .flush = flush},
    };
    CHECK(xiaotai_ui_video_presenter_register(0, show, NULL) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(!xiaotai_ui_surface_register(&desc, NULL, NULL));
    if (enabled) CHECK(!xiaotai_ui_video_presenter_register(0, show, &data));
    static const xiaotai_module_t ui = {.name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start};
    static const xiaotai_application_t app = {.name = "fixture", .init = init};
    static const xiaotai_module_t *const mods[] = {&ui};
    static const xiaotai_application_t *const apps[] = {&app};
    CHECK(!xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 1, .applications = apps, .application_count = 1,
    }));
    CHECK(xiaotai_ui_video_presenter_register(0, NULL, NULL) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_ui_host_exclusive_video_rect(&ui_display_at(0)->host, query) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_ui_video_try_present(0, &frame, 0) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_ui_video_try_present(0, NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    exclusive = true;
    submit(NULL);
    submit(&(xiaotai_view_t){.kind = XIAOTAI_VIEW_CALL, .flags = XIAOTAI_VIEW_VIDEO});
    step(false);
    if (enabled) exercise();
    else {
        step(true);
        CHECK(tried == XIAOTAI_ERR_NOT_SUPPORTED && placements && paints && pixels == 40 * 32);
    }
    xiaotai_ui_reset();
    xiaotai_framework_reset();
}

static uint32_t clock_ms(void) { return now; }

int main(void)
{
    CHECK(!xiaotai_signal_init(&done));
    ui_core_set_clock(clock_ms);
    ui_driver_manual(true);
    run(true);
    run(false);
    ui_driver_manual(false);
    ui_core_set_clock(NULL);
    xiaotai_signal_deinit(&done);
    return 0;
}
