// SPDX-License-Identifier: MIT
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include "xiaotai/theme_compact.h"
#include "xiaotai/theme_lcd320.h"
#include "lvgl.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

/* Observe the kit boundary, including the state and fade out-parameter. */
static int kit;

uint32_t __wrap_xiaotai_theme_lcd_farewell(void *state, bool begins, uint32_t *fade_ms)
{
    assert(state == &kit && begins && fade_ms);
    *fade_ms = 120;
    return 400;
}

uint32_t __wrap_xiaotai_theme_lcd_sleep_sooner(void *state)
{
    assert(state == &kit);
    return 700;
}

static const uint8_t pixels[12] = {0};
static const xiaotai_ui_image_t images[] = {
    {"rgb", 2, 2, XIAOTAI_IMAGE_RGB565, pixels, 8},
    {"alpha", 2, 2, XIAOTAI_IMAGE_RGB565A8, pixels, 12},
};
static const lv_image_dsc_t *source;
static unsigned drops;
static xiaotai_signal_t ready;

void __real_lv_image_cache_drop(const void *src);
void __wrap_lv_image_cache_drop(const void *src)
{
    if (source && src == source && source->data == pixels) ++drops;
    __real_lv_image_cache_drop(src);
}

static lv_obj_t *find_picture(lv_obj_t *obj)
{
    if (lv_obj_check_type(obj, &lv_image_class)) {
        const void *src = lv_image_get_src(obj);
        if (lv_image_src_get_type(src) == LV_IMAGE_SRC_VARIABLE &&
            ((const lv_image_dsc_t *)src)->data == pixels) return obj;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i) {
        lv_obj_t *found = find_picture(lv_obj_get_child(obj, (int32_t)i));
        if (found) return found;
    }
    return NULL;
}

static int present(void *ctx, const xiaotai_ui_surface_rect_t *area, const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    (void)area;
    (void)src;
    return 0;
}

static xiaotai_err_t init(void)
{
    assert(!xiaotai_engine_ui_init());
    assert(!xiaotai_ui_image_register(&images[0]));
    assert(!xiaotai_ui_image_register(&images[1]));
    return xiaotai_engine_theme_compact_init();
}

static void show(void *arg)
{
    xiaotai_view_show(arg);
    xiaotai_signal_give(&ready);
}

static void render(const char *name)
{
    xiaotai_view_t view = {.kind = XIAOTAI_VIEW_CODE, .id = "code", .image = name};
    assert(!xiaotai_run(show, &view));
    assert(xiaotai_signal_take(&ready, 5000));
    assert(!xiaotai_ui_external_step(0));
}

int main(void)
{
    uint32_t fade = 0;
    assert(xiaotai_theme_lcd320.farewell && xiaotai_theme_lcd320.sleep_sooner);
    assert(xiaotai_theme_lcd320.farewell(&kit, true, &fade) == 400 && fade == 120);
    assert(xiaotai_theme_lcd320.sleep_sooner(&kit) == 700);

    /* Step a real compact page on this thread, without racing the renderer. */
    const xiaotai_ui_surface_t surface = {
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(surface), .width = 360, .height = 360,
        .mode = XIAOTAI_UI_SURFACE_PARTIAL, .strip_rows = 32, .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
        .ops.present = present,
    };
    static const xiaotai_module_t ui = {.name = "ui", .init = init, .start = xiaotai_engine_ui_start};
    const xiaotai_module_t *mods[] = {&ui};
    assert(!xiaotai_signal_init(&ready));
    assert(!xiaotai_ui_external_register(&surface, NULL));
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){.modules = mods, .module_count = 1}));
    xiaotai_engine_ui_start();
    for (unsigned i = 0; i < 2; ++i) {
        render(images[i].name);
        lv_obj_t *picture = find_picture(lv_screen_active());
        assert(picture);
        source = lv_image_get_src(picture);
        /* A missing name keeps the layout and widget alive, unlike NULL. */
        render("missing");
        assert(drops == i + 1);
        assert(lv_obj_is_valid(picture) && !lv_image_get_src(picture));
        assert(!source->data && !source->data_size && !source->header.w && !source->header.h);
        source = NULL;
    }
    assert(!xiaotai_ui_external_close());
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&ready);
    return 0;
}
