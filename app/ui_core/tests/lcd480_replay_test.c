// SPDX-License-Identifier: MIT
/* The owner stages views. The manual display consumes a complete batch of
 * pointer samples per step, including taps shorter than a large refresh. */
#include "ui_internal.h"
#include "xiaotai/framework.h"
#include "xiaotai/theme_lcd480.h"
#include "xiaotai_mem_host.h"

#include <assert.h>
#include <string.h>

static xiaotai_signal_t done;
static uint32_t now;
static xiaotai_ui_pointer_sample_t finger;
static uint16_t width, height;
static unsigned hits, starts, ends;
static int32_t value;

static int present(void *ctx, const xiaotai_ui_surface_rect_t *rect, const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    assert(rect->width && rect->height && rect->height <= 32);
    assert(rect->x + rect->width <= width && rect->y + rect->height <= height);
    const unsigned bytes = width == height ? 4U : 2U;
    assert(src->size_bytes == rect->width * rect->height * bytes);
    assert(src->stride_bytes == rect->width * bytes);
    return XIAOTAI_UI_SURFACE_OK;
}

static xiaotai_err_t read_touch(void *ctx, xiaotai_ui_pointer_sample_t *sample)
{
    (void)ctx;
    *sample = finger;
    return XIAOTAI_OK;
}

static void record(const xiaotai_args_t *args, void *ctx)
{
    (void)ctx;
    ++hits;
    starts += !strcmp(args->text, XIAOTAI_ARG_PRESS);
    ends += !strcmp(args->text, XIAOTAI_ARG_RELEASE);
    value = args->value;
}

static xiaotai_err_t init(void)
{
    assert(xiaotai_intent_handle("test.select", record, NULL) == XIAOTAI_OK);
    return xiaotai_engine_theme_lcd480_init();
}

static void stage(void *arg)
{
    if (arg) xiaotai_view_show(arg);
    xiaotai_signal_give(&done);
}

static void sync_owner(const xiaotai_view_t *view)
{
    assert(xiaotai_run(stage, (void *)view) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&done, 5000));
}

static void step(void)
{
    now += 40;
    ui_driver_step(ui_display_at(0), now);
    sync_owner(NULL);
}

static xiaotai_ui_control_t show(const xiaotai_view_t *view, uint8_t element, unsigned index)
{
    sync_owner(view);
    step();
    ui_display_t *d = ui_display_at(0);
    xiaotai_ui_control_t rows[24];
    ui_lvgl_enter(d);
    const size_t count = xiaotai_theme_lcd480.controls(d->theme_state, rows, 24);
    ui_lvgl_leave(d);
    assert(count && count <= 24);
    step();
    uint16_t w, h;
    assert(xiaotai_ui_host_preview(0, &w, &h, NULL, 0) && w == width && h == height);
    const xiaotai_ui_control_t *found = NULL;
    for (size_t i = 0; i < count; ++i) {
        const xiaotai_ui_control_t *r = &rows[i];
        assert(r->x >= 0 && r->y >= 0 && r->width && r->height);
        assert(r->x + r->width <= width && r->y + r->height <= height);
        if (r->layer == view->layer && r->element == element && r->index == index) found = r;
    }
    assert(found);
    return *found;
}

static void sample(xiaotai_ui_control_t row, bool down, bool failed)
{
    finger = (xiaotai_ui_pointer_sample_t){.x = row.x + row.width / 2, .y = row.y + row.height / 2, .pressed = down};
    const ui_sample_t s = {.x = finger.x, .y = finger.y, .at_us = (int64_t)now * 1000 + (down ? 1000 : 9000),
                           .down = down, .failed = failed};
    ui_pointer_push(ui_display_at(0), &s);
}

static void tap(xiaotai_ui_control_t row, int32_t expected)
{
    const unsigned before = hits;
    sample(row, true, false);
    sample(row, false, true);
    step();
    assert(hits == before);
    sample(row, true, false);
    sample(row, false, false);
    step();
    assert(hits == before + 1 && value == expected);

    /* A later idle read failure cannot cancel an already sampled release. */
    sample(row, true, false);
    step();
    sample(row, false, false);
    ui_pointer_push(ui_display_at(0), &(ui_sample_t){.at_us = (int64_t)now * 1000 + 11000, .failed = true});
    step();
    assert(hits == before + 2 && value == expected);
}

static void replay(void)
{
    const xiaotai_view_item_t person = {.label = "联系人", .intent = "test.select", .value = 42};
    const xiaotai_view_t list = {.id = "contacts", .kind = XIAOTAI_VIEW_LIST, .items = &person, .item_count = 1};
    const xiaotai_ui_control_t first = show(&list, XIAOTAI_UI_ELEMENT_ITEM, 0);
    tap(first, 42);
    /* An out-of-range pressed sample is not a release over the last good point. */
    const unsigned selected = hits;
    sample(first, true, false);
    step();
    finger.x = width;
    step();
    finger.pressed = false;
    step();
    assert(hits == selected);
    tap(first, 42);

    const xiaotai_view_indicator_t wifi = {.icon = XIAOTAI_ICON_WIFI, .level = 3, .intent = "test.select", .value = 8};
    const xiaotai_view_action_t face = {.role = XIAOTAI_ROLE_PRIMARY, .intent = "test.select", .value = 9};
    const xiaotai_view_t talk = {.id = "talk", .kind = XIAOTAI_VIEW_TALK, .emotion = "happy",
        .phase = XIAOTAI_TALK_SPEAKING, .text = "你好，正在回答。", .indicators = &wifi, .indicator_count = 1,
        .actions = &face, .action_count = 1};
    tap(show(&talk, XIAOTAI_UI_ELEMENT_INDICATOR, 0), 8);
    tap(show(&talk, XIAOTAI_UI_ELEMENT_ACTION, 0), 9);

    xiaotai_view_action_t answer = {.label = "接听", .icon = XIAOTAI_ICON_ACCEPT, .role = XIAOTAI_ROLE_PRIMARY,
                                    .intent = "test.select", .value = 10};
    const xiaotai_view_t call = {.id = "ring", .kind = XIAOTAI_VIEW_CALL, .actions = &answer, .action_count = 1};
    const xiaotai_ui_control_t key = show(&call, XIAOTAI_UI_ELEMENT_ACTION, 0);
    const unsigned before = hits;
    sample(key, true, false);
    step();
    ++answer.value;
    sync_owner(&call);
    sample(key, false, false);
    step();
    assert(hits == before);
    tap(key, 11);
    if (width == height) {
        xiaotai_view_t video = call;
        video.flags = XIAOTAI_VIEW_VIDEO;
        const xiaotai_ui_control_t button = show(&video, XIAOTAI_UI_ELEMENT_ACTION, 0);
        assert(button.y >= (int)(594U * height / 720U));
        tap(button, 11);
        answer.icon = NULL;
        const xiaotai_ui_control_t text = show(&video, XIAOTAI_UI_ELEMENT_ACTION, 0);
        assert(text.y >= (int)(594U * height / 720U));
    }

    const xiaotai_view_action_t hold = {.label = "按住说话", .trigger = XIAOTAI_TRIGGER_HOLD,
                                        .intent = "test.select", .value = 12};
    const xiaotai_view_t room = {.id = "room", .kind = XIAOTAI_VIEW_LIST, .actions = &hold, .action_count = 1};
    const xiaotai_ui_control_t ptt = show(&room, XIAOTAI_UI_ELEMENT_ACTION, 0);
    sample(ptt, true, false);
    sample(ptt, false, true);
    step();
    step();
    assert(starts == 1 && ends == 1 && value == 12);
}

static void run(uint16_t w, uint16_t h)
{
    width = w;
    height = h;
    hits = starts = ends = 0;
    const xiaotai_ui_surface_t surface = {.version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(surface),
        .width = w, .height = h, .pixel_format = w == h ? XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 : XIAOTAI_UI_SURFACE_PIXEL_RGB565, .strip_rows = 32,
        .flags = XIAOTAI_UI_SURFACE_HAS_TOUCH, .mode = XIAOTAI_UI_SURFACE_PARTIAL, .ops.present = present};
    const xiaotai_ui_pointer_ops_t pointer = {.read = read_touch};
    assert(xiaotai_ui_surface_register(&surface, &pointer, NULL) == XIAOTAI_OK);
    static const xiaotai_module_t ui = {.name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start};
    static const xiaotai_application_t app = {.name = "fixture", .init = init};
    static const xiaotai_module_t *const mods[] = {&ui};
    static const xiaotai_application_t *const apps[] = {&app};
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 1, .applications = apps, .application_count = 1}) == XIAOTAI_OK);
    now = ui_now_ms();
    assert(xiaotai_theme_lcd480.match(&surface) > 0);
    assert(xiaotai_ui_tap(0, w, h - 1) == XIAOTAI_ERR_INVALID_ARG);
    replay();
    xiaotai_ui_reset();
    xiaotai_framework_reset();
}

int main(void)
{
    assert(xiaotai_signal_init(&done) == XIAOTAI_OK);
    ui_driver_manual(true);
    run(800, 480);
    /* The framework keeps its storage and command registry across resets. */
    const int64_t outstanding = xiaotai_mem_host_outstanding();
    run(480, 320);
    assert(xiaotai_mem_host_outstanding() == outstanding);
    run(1024, 600);
    assert(xiaotai_mem_host_outstanding() == outstanding);
    run(800, 480);
    assert(xiaotai_mem_host_outstanding() == outstanding);
    run(720, 720);
    assert(xiaotai_mem_host_outstanding() == outstanding);
    run(481, 481);
    assert(xiaotai_mem_host_outstanding() == outstanding);
    ui_driver_manual(false);
    xiaotai_signal_deinit(&done);
    return 0;
}
