// SPDX-License-Identifier: MIT
#include "lcd_pages.h"
#include "xiaotai_mem_host.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

static unsigned fail_at;
#define INJECT(create) \
    lv_obj_t *__real_##create(lv_obj_t *); \
    lv_obj_t *__wrap_##create(lv_obj_t *parent) \
    { \
        if (fail_at && !--fail_at) return NULL; \
        return __real_##create(parent); \
    }
INJECT(lv_obj_create)
INJECT(lv_label_create)
INJECT(lv_image_create)
INJECT(lv_qrcode_create)

static unsigned opened, toasts, controls, closed;

static xiaotai_err_t custom_open(const xiaotai_ui_host_t *host, const xiaotai_ui_canvas_t *canvas,
                                 const xiaotai_ui_layer_t *layer, void **state)
{
    (void)host;
    CHECK(canvas->root && layer->present);
    *state = &opened;
    ++opened;
    return XIAOTAI_OK;
}

static void custom_update(void *state, const xiaotai_ui_canvas_t *canvas, const xiaotai_ui_layer_t *layer,
                          const xiaotai_ui_scene_t *scene)
{
    CHECK(state == &opened && canvas->root && layer && scene);
}

static bool custom_toast(void *state, const char *text)
{
    CHECK(state == &opened && text);
    ++toasts;
    return true;
}

static size_t custom_controls(void *state, xiaotai_ui_control_t *out, size_t capacity)
{
    CHECK(state == &opened && !out && !capacity);
    ++controls;
    return 0;
}

static void custom_close(void *state)
{
    CHECK(state == &opened);
    ++closed;
}

const xiaotai_ui_template_t *__wrap_xiaotai_ui_template_find(const xiaotai_ui_host_t *host, const char *name)
{
    (void)host;
    CHECK(name);
    static const xiaotai_ui_template_t custom = {
        .open = custom_open, .update = custom_update, .close = custom_close,
        .toast = custom_toast, .controls = custom_controls};
    return &custom;
}

static void custom_root_oom(lcd_state_t *s)
{
    xiaotai_ui_scene_t scene = {
        .page = {.present = true, .view = {.kind = XIAOTAI_VIEW_CUSTOM, .custom = "test"}},
        .toast = {.present = true, .view = {.text = "Notice"}}};
    s->root = lv_screen_active();
    s->asleep = true;
    fail_at = 1;
    xiaotai_theme_lcd_render(s, &scene);
    CHECK(!fail_at && !s->layers[XIAOTAI_LAYER_PAGE].root);
    CHECK(!xiaotai_theme_lcd_controls(s, NULL, 0));
    CHECK(!opened && !toasts && !controls && !closed);

    /* Rebuilding clears the failed layer, then opens the same template. */
    xiaotai_theme_lcd_render(s, &scene);
    CHECK(!xiaotai_theme_lcd_controls(s, NULL, 0));
    CHECK(opened == 1 && toasts == 1 && controls == 1 && !closed);
    xiaotai_theme_lcd_render(s, &(xiaotai_ui_scene_t){0});
    CHECK(closed == 1 && !lv_obj_get_child_count(s->root));
}

int main(void)
{
    lv_init();
    lv_display_t *display = lv_display_create(320, 240);
    CHECK(display);
    lcd_state_t s = {.layout = {320, 240}, .m = {.text = LV_FONT_DEFAULT, .number = LV_FONT_DEFAULT, .dp = 16}};
    lcd_layer_t layer = {.content = lv_screen_active(), .unit = s.layout, .canvas = {.width = 320, .height = 240}};
    const int64_t baseline = xiaotai_mem_host_outstanding();
    /* Title, subtitle, status, timer, scroller, digits, plate, image, QR. */
    for (unsigned i = 1; i <= 9; ++i) {
        fail_at = i;
        CHECK(!lcd_pages_open(&s, &layer, XIAOTAI_VIEW_CODE, XIAOTAI_LAYER_PAGE));
        CHECK(!fail_at && !lv_obj_get_child_count(layer.content));
        CHECK(xiaotai_mem_host_outstanding() == baseline);
        lcd_pages_t *pages = lcd_pages_open(&s, &layer, XIAOTAI_VIEW_CODE, XIAOTAI_LAYER_PAGE);
        CHECK(pages && lv_obj_get_child_count(layer.content) == 9);
        lv_obj_clean(layer.content);
        lcd_pages_free(pages);
        CHECK(xiaotai_mem_host_outstanding() == baseline);
    }
    /* The action and instruction row are allocated lazily on update.
     * A subsequent tick must be able to finish a failed control. */
    const xiaotai_view_item_t item = {.label = "Step"};
    const xiaotai_view_action_t toggle = {.label = "QR", .intent = "toggle"};
    const xiaotai_ui_layer_t code = {.changed = XIAOTAI_CHANGED_IDENTITY,
        .view = {.kind = XIAOTAI_VIEW_CODE, .text = "012345", .items = &item, .item_count = 1,
                 .actions = &toggle, .action_count = 1}};
    s.m.icons = LV_FONT_DEFAULT;
    for (unsigned i = 1; i <= 5; ++i) {
        lcd_pages_t *pages = lcd_pages_open(&s, &layer, XIAOTAI_VIEW_CODE, XIAOTAI_LAYER_PAGE);
        CHECK(pages);
        fail_at = i;
        lcd_pages_update(pages, &code, 0);
        CHECK(!fail_at);
        lcd_pages_update(pages, &code, 20);
        CHECK(layer.action[0].obj && layer.action[0].label);
        lv_obj_clean(layer.content);
        lcd_pages_free(pages);
        layer.action[0] = (lcd_control_t){0};
        CHECK(xiaotai_mem_host_outstanding() == baseline);
    }
    custom_root_oom(&s);
    CHECK(xiaotai_mem_host_outstanding() == baseline);
    lv_display_delete(display);
    lv_deinit();
    return 0;
}
