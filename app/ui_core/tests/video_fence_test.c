// SPDX-License-Identifier: MIT
#include "ui_internal.h"
#include "lvgl.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

static xiaotai_signal_t flushing, resume_flush, polling, resume_poll, started, done, refreshed;
static atomic_bool hold_flush, after_clear;
static atomic_uint callbacks, releases;

static int present(void *ctx, const xiaotai_ui_surface_rect_t *area, const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    CHECK(area->width && src->pixels && !ui_driver_context(ui_display_at(0)));
    if (atomic_exchange(&hold_flush, false)) {
        xiaotai_signal_give(&flushing);
        CHECK(xiaotai_signal_take(&resume_flush, 3000));
    }
    if (atomic_load(&after_clear)) xiaotai_signal_give(&refreshed);
    return XIAOTAI_UI_SURFACE_OK;
}

static int match(const xiaotai_ui_surface_t *s) { return s->width == 64; }

static xiaotai_err_t start(const xiaotai_ui_host_t *host, void **state)
{
    lv_obj_t *image = lv_image_create(lv_display_get_screen_active(xiaotai_ui_host_root(host)));
    CHECK(image);
    lv_obj_set_size(image, 64, 64);
    *state = image;
    return xiaotai_ui_host_video_region(host, image);
}

static void render(void *state, const xiaotai_ui_scene_t *scene)
{
    (void)scene;
    lv_obj_invalidate(state);
}

static xiaotai_err_t init(void)
{
    static const xiaotai_theme_t theme = {
        .name = "video", .backend = XIAOTAI_UI_BACKEND_LVGL, .match = match, .start = start, .render = render,
    };
    return xiaotai_ui_theme_register(&theme);
}

static bool pending(void *ctx)
{
    CHECK(ctx == &callbacks && !atomic_load(&after_clear));
    atomic_fetch_add(&callbacks, 1);
    xiaotai_signal_give(&polling);
    CHECK(xiaotai_signal_take(&resume_poll, 3000));
    CHECK(!atomic_load(&after_clear) && !atomic_load(&releases));
    return true;
}

static bool paint(void *ctx, const xiaotai_ui_draw_target_t *target,
                  uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    (void)ctx; (void)target; (void)x; (void)y; (void)w; (void)h;
    atomic_fetch_add(&callbacks, 1);
    return false;
}

static void release(void) { atomic_fetch_add(&releases, 1); }

static void install(void *unused)
{
    (void)unused;
    CHECK(xiaotai_on_owner());
    const xiaotai_ui_video_source_t source = {.pending = pending, .paint = paint, .ctx = &callbacks};
    CHECK(!xiaotai_ui_video_set(0, &source, 1));
    xiaotai_ui_video_clear(0, 1);
    CHECK(!xiaotai_ui_video_set(0, &source, 1));
    CHECK(!ui_video_install(0, &source, 2, release));
    xiaotai_ui_video_clear(0, 1);
    CHECK(xiaotai_ui_video_set(0, &source, 1) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_ui_info_t info;
    CHECK(!xiaotai_ui_inspect(0, &info) && info.video_stale == 2);
    xiaotai_view_show(&(xiaotai_view_t){.kind = XIAOTAI_VIEW_CALL, .flags = XIAOTAI_VIEW_VIDEO});
    xiaotai_signal_give(&done);
}

static void clear(void *unused)
{
    (void)unused;
    xiaotai_signal_give(&started);
    xiaotai_ui_video_clear(0, 2);
    atomic_store(&after_clear, true);
    xiaotai_signal_give(&done);
}

int main(int argc, char **argv)
{
    (void)argv;
    const bool slow_start = argc == 1;
    xiaotai_signal_t *signals[] = {&flushing, &resume_flush, &polling, &resume_poll, &started, &done, &refreshed};
    for (size_t i = 0; i < sizeof signals / sizeof *signals; ++i) CHECK(!xiaotai_signal_init(signals[i]));
    const xiaotai_ui_surface_t desc = {
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(desc), .width = 64, .height = 64,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565, .strip_rows = 16,
        .mode = XIAOTAI_UI_SURFACE_PARTIAL, .ops.present = present,
    };
    uint8_t index;
    CHECK(!xiaotai_ui_surface_register(&desc, NULL, &index) && !index);
    static const xiaotai_module_t ui = {.name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start};
    static const xiaotai_application_t app = {.name = "fixture", .init = init};
    static const xiaotai_module_t *const mods[] = {&ui};
    static const xiaotai_application_t *const apps[] = {&app};
    atomic_store(&hold_flush, slow_start);
    CHECK(!xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 1, .applications = apps, .application_count = 1
    }));
    if (slow_start) CHECK(xiaotai_signal_take(&flushing, 2000));
    if (!slow_start) {
        const xiaotai_ui_video_source_t source = {.pending = pending, .paint = paint, .ctx = &callbacks};
        CHECK(xiaotai_ui_video_set(0, &source, 1) == XIAOTAI_ERR_INVALID_STATE);
    }
    CHECK(!xiaotai_run(install, NULL));
    CHECK(xiaotai_signal_take(&done, 500));
    if (slow_start) {
        CHECK(!atomic_load(&callbacks));
        xiaotai_delay_ms(350); /* Exercise diagnostics without returning the buffer. */
        xiaotai_signal_give(&resume_flush);
    }
    CHECK(xiaotai_signal_take(&polling, 2000));
    CHECK(!xiaotai_run(clear, NULL));
    CHECK(xiaotai_signal_take(&started, 1000));
    CHECK(!xiaotai_signal_take(&done, 30));
    atomic_store(&hold_flush, true);
    xiaotai_signal_give(&resume_poll);
    CHECK(xiaotai_signal_take(&flushing, 2000));
    CHECK(xiaotai_signal_take(&done, 500));
    CHECK(atomic_load(&releases) == 1);
    xiaotai_signal_give(&resume_flush);
    CHECK(xiaotai_signal_take(&refreshed, 1000));
    CHECK(!xiaotai_ui_refresh(0));
    CHECK(xiaotai_signal_take(&refreshed, 1000));
    xiaotai_ui_reset();
    xiaotai_framework_reset();
    CHECK(atomic_load(&callbacks) == 1 && atomic_load(&releases) == 1);
    for (size_t i = 0; i < sizeof signals / sizeof *signals; ++i) xiaotai_signal_deinit(signals[i]);
    return 0;
}
