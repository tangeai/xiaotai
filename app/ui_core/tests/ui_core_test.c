// SPDX-License-Identifier: MIT
/* Host tests for Layer-1 pure C11 app/ui_core: surface registration, theme
 * matching/override, view store & layers, navigation intents, power state,
 * and shared key_gesture integration. */
#include "xiaotai/framework.h"
#include "xiaotai/key_gesture.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_config.h"
#include "xiaotai/ui_surface.h"
#include "xiaotai/ui_theme.h"
#include "xiaotai/view.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    atomic_uint presents;
    atomic_uint brightness;
    atomic_uint fail_target;
    atomic_uint target_writes;
    uint8_t last_frame[1024];
} fake_surface_t;

static int fake_present(void *ctx, const xiaotai_ui_surface_rect_t *rect, const xiaotai_ui_surface_buffer_t *src)
{
    fake_surface_t *s = ctx;
    assert(rect && src && src->pixels);
    assert(rect->x == 0 && rect->y == 0 && rect->width == 128 && rect->height == 64);
    if (src->size_bytes <= sizeof(s->last_frame)) {
        memcpy(s->last_frame, src->pixels, src->size_bytes);
    }
    atomic_fetch_add(&s->presents, 1U);
    return XIAOTAI_UI_SURFACE_OK;
}

static int fake_set_backlight(void *ctx, uint8_t percent)
{
    fake_surface_t *s = ctx;
    if (percent == 65U) {
        atomic_fetch_add(&s->target_writes, 1U);
        if (atomic_load(&s->fail_target)) {
            atomic_fetch_sub(&s->fail_target, 1U);
            return XIAOTAI_UI_SURFACE_ERR_BUSY;
        }
    }
    atomic_store(&s->brightness, percent);
    return XIAOTAI_UI_SURFACE_OK;
}

static xiaotai_ui_surface_t make_mono_surface(fake_surface_t *ctx)
{
    return (xiaotai_ui_surface_t){
        .version = XIAOTAI_UI_SURFACE_VERSION,
        .size = sizeof(xiaotai_ui_surface_t),
        .phys_width = 128,
        .phys_height = 64,
        .width = 128,
        .height = 64,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB,
        .mode = XIAOTAI_UI_SURFACE_FULL,
        .rotation = 0,
        .flags = XIAOTAI_UI_SURFACE_DIMMABLE,
        .ops = {
            .present = fake_present,
            .set_backlight = fake_set_backlight,
        },
        .ctx = ctx,
    };
}

typedef struct {
    const xiaotai_ui_host_t *host;
    uint32_t draws;
    uint8_t last_layer_mask;
    uint16_t last_focus;
    uint8_t buf[1024];
} dummy_theme_state_t;

static int dummy_match(const xiaotai_ui_surface_t *desc)
{
    if (!desc) return 0;
    return desc->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB && desc->width == 128 && desc->height == 64
        ? 80 : 0;
}

static const xiaotai_ui_host_t *s_dummy_host;

static xiaotai_err_t dummy_start(const xiaotai_ui_host_t *host, void **state)
{
    static dummy_theme_state_t s;
    memset(&s, 0, sizeof(s));
    s.host = host;
    s_dummy_host = host;
    *state = &s;
    return XIAOTAI_OK;
}

static void dummy_stop(void *state) { (void)state; }

static void dummy_render(void *state, const xiaotai_ui_scene_t *scene)
{
    dummy_theme_state_t *s = state;
    ++s->draws;
    s->last_layer_mask = (uint8_t)((scene->page.present ? 1U : 0U) |
                                   (scene->overlay.present ? 2U : 0U) |
                                   (scene->toast.present ? 4U : 0U));
    s->last_focus = scene->page.focus;
    memset(s->buf, (int)(0xA0U + (s->draws & 0x0FU)), sizeof(s->buf));
    if (scene->toast.present) s->buf[0] = 0x55U;
    if (scene->overlay.present) s->buf[1] = 0x33U;
    (void)xiaotai_ui_host_present(s->host, s->buf, sizeof(s->buf));
}

static atomic_uint farewell_ms;

static uint32_t dummy_farewell(void *state, bool begins, uint32_t *fade_ms)
{
    (void)state;
    if (!begins) return 0;
    *fade_ms = atomic_load(&farewell_ms);
    return *fade_ms;
}

static const xiaotai_theme_t s_dummy_theme = {
    .name = "dummy_mono",
    .backend = XIAOTAI_UI_BACKEND_FRAME,
    .stack_bytes = XIAOTAI_UI_OWNER_THEME_STACK_BYTES,
    .match = dummy_match,
    .start = dummy_start,
    .render = dummy_render,
    .farewell = dummy_farewell,
    .stop = dummy_stop,
};

static xiaotai_signal_t s_sync;
static atomic_uint s_intent_hits;
static atomic_int s_last_intent_val;
static atomic_uint s_sleep_events;
static atomic_uint s_rejected_events;
static atomic_uint s_interaction_events;

static void handle_item_intent(const xiaotai_args_t *args, void *ctx)
{
    (void)ctx;
    if (args) atomic_store(&s_last_intent_val, args->value);
    atomic_fetch_add(&s_intent_hits, 1U);
}

static void on_ui_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->name) return;
    if (!strcmp(event->name, XIAOTAI_EVENT_UI_SLEEP)) atomic_fetch_add(&s_sleep_events, 1U);
    else if (!strcmp(event->name, XIAOTAI_EVENT_UI_REJECTED)) atomic_fetch_add(&s_rejected_events, 1U);
    else if (!strcmp(event->name, XIAOTAI_EVENT_UI_INTERACTION)) atomic_fetch_add(&s_interaction_events, 1U);
}

typedef struct {
    void (*fn)(void *);
    void *ctx;
} owner_job_t;

static void owner_runner(void *arg)
{
    const owner_job_t *job = arg;
    job->fn(job->ctx);
    xiaotai_signal_give(&s_sync);
}

static void run_on_owner(void (*fn)(void *), void *ctx)
{
    owner_job_t job = {fn, ctx};
    assert(xiaotai_run(owner_runner, &job) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_sync, 5000U));
}

static void wait_for_presents(fake_surface_t *surf, unsigned target)
{
    for (unsigned i = 0; i < 200U && atomic_load(&surf->presents) < target; ++i) {
        xiaotai_delay_ms(10U);
    }
    assert(atomic_load(&surf->presents) >= target);
}

static void test_surface_validation(void)
{
    fake_surface_t surf = {0};
    uint8_t idx = 0xFFU;
    xiaotai_ui_reset();

    assert(xiaotai_ui_surface_register(NULL, NULL, &idx) == XIAOTAI_ERR_INVALID_ARG);

    xiaotai_ui_surface_t bad = make_mono_surface(&surf);
    bad.version = 0;
    assert(xiaotai_ui_surface_register(&bad, NULL, &idx) == XIAOTAI_ERR_INVALID_ARG);

    bad = make_mono_surface(&surf);
    bad.size = 1;
    assert(xiaotai_ui_surface_register(&bad, NULL, &idx) == XIAOTAI_ERR_INVALID_ARG);

    bad = make_mono_surface(&surf);
    bad.width = 0;
    assert(xiaotai_ui_surface_register(&bad, NULL, &idx) == XIAOTAI_ERR_INVALID_ARG);

    bad = make_mono_surface(&surf);
    bad.ops.present = NULL;
    assert(xiaotai_ui_surface_register(&bad, NULL, &idx) == XIAOTAI_ERR_INVALID_ARG);

    /* Invalid pixel_format and out-of-range rotation must be rejected. */
    bad = make_mono_surface(&surf);
    bad.pixel_format = 99U;
    assert(xiaotai_ui_surface_register(&bad, NULL, &idx) == XIAOTAI_ERR_INVALID_ARG);

    bad = make_mono_surface(&surf);
    bad.rotation = 4U;
    assert(xiaotai_ui_surface_register(&bad, NULL, &idx) == XIAOTAI_ERR_INVALID_ARG);

    /* Up to 8 surfaces accepted, 9th rejected with NO_MEM. */
    xiaotai_ui_surface_t ok = make_mono_surface(&surf);
    for (uint8_t i = 0; i < 8U; ++i) {
        assert(xiaotai_ui_surface_register(&ok, NULL, &idx) == XIAOTAI_OK);
        assert(idx == i);
    }
    assert(xiaotai_ui_surface_register(&ok, NULL, &idx) == XIAOTAI_ERR_NO_MEM);

    xiaotai_ui_reset();
    printf("PASS: surface validation\n");
}

static unsigned s_draw_priority;
static unsigned s_pointer_priority;

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *, xiaotai_task_t *);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *out)
{
    if (!strcmp(cfg->name, "xt_ui")) s_draw_priority = cfg->priority;
    if (!strcmp(cfg->name, "xt_touch")) s_pointer_priority = cfg->priority;
    return __real_xiaotai_task_create(cfg, out);
}

static xiaotai_err_t read_idle_pointer(void *ctx, xiaotai_ui_pointer_sample_t *out)
{
    (void)ctx;
    *out = (xiaotai_ui_pointer_sample_t){0};
    return XIAOTAI_OK;
}

static xiaotai_err_t register_threaded_theme(void)
{
    /* Exceed the owner-timer budget so the display gets its own task. */
    static xiaotai_theme_t theme;
    theme = s_dummy_theme;
    theme.stack_bytes = XIAOTAI_UI_OWNER_THEME_STACK_BYTES + 1U;
    return xiaotai_ui_theme_register(&theme);
}

static void test_default_task_priorities(void)
{
    fake_surface_t surf = {0};
    xiaotai_ui_surface_t desc = make_mono_surface(&surf);
    desc.flags |= XIAOTAI_UI_SURFACE_HAS_TOUCH;
    const xiaotai_ui_pointer_ops_t pointer = {.read = read_idle_pointer};
    assert(xiaotai_ui_surface_register(&desc, &pointer, NULL) == XIAOTAI_OK);
    static const xiaotai_module_t ui = {.name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start};
    static const xiaotai_module_t theme = {.name = "theme", .init = register_threaded_theme};
    static const xiaotai_module_t *const mods[] = {&ui, &theme};
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){.modules = mods, .module_count = 2}) == XIAOTAI_OK);
    /* Join both tasks before inspecting the priorities recorded at creation. */
    xiaotai_ui_reset();
    xiaotai_framework_reset();

    const unsigned audio_priority = 5U;
    assert(XIAOTAI_UI_TASK_PRIORITY == 3U);
    assert(s_draw_priority == XIAOTAI_UI_TASK_PRIORITY);
    assert(s_pointer_priority == 4U);
    assert(s_draw_priority < audio_priority && s_pointer_priority < audio_priority);
}

static xiaotai_err_t fixture_app_init(void)
{
    assert(xiaotai_ui_theme_register(&s_dummy_theme) == XIAOTAI_OK);
    assert(xiaotai_ui_theme_register(&s_dummy_theme) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_intent_handle("item.pick", handle_item_intent, NULL) == XIAOTAI_OK);
    assert(xiaotai_event_subscribe(XIAOTAI_EVENT_UI_SLEEP, on_ui_event, NULL) == XIAOTAI_OK);
    assert(xiaotai_event_subscribe(XIAOTAI_EVENT_UI_REJECTED, on_ui_event, NULL) == XIAOTAI_OK);
    assert(xiaotai_event_subscribe(XIAOTAI_EVENT_UI_INTERACTION, on_ui_event, NULL) == XIAOTAI_OK);
    return XIAOTAI_OK;
}

static void show_view_cb(void *arg) { xiaotai_view_show((const xiaotai_view_t *)arg); }

static void post_intent_cb(void *arg)
{
    const char *intent = arg;
    (void)xiaotai_intent_post(intent, &(xiaotai_args_t){.value = 0});
}

static void expect_recovery(fake_surface_t *s, unsigned failures)
{
    for (unsigned i = 0; i < 200 && (!xiaotai_ui_awake(0) || atomic_load(&s->brightness) != 65U); ++i)
        xiaotai_delay_ms(10);
    assert(xiaotai_ui_awake(0) && atomic_load(&s->brightness) == 65U);
    assert(atomic_load(&s->target_writes) == failures + 1U);
}

static void test_backlight_retry(fake_surface_t *s)
{
    /* Fail only the final write, not the intermediate rise levels. */
    atomic_store(&farewell_ms, 90);
    assert(!xiaotai_ui_set_sleep_timeout(20));
    for (unsigned i = 0; i < 200 && xiaotai_ui_awake(0); ++i) xiaotai_delay_ms(10);
    assert(!xiaotai_ui_awake(0) && !atomic_load(&s->brightness));
    assert(!xiaotai_ui_set_sleep_timeout(0));
    atomic_store(&s->target_writes, 0);
    atomic_store(&s->fail_target, 2);
    assert(!xiaotai_ui_wake(0));
    expect_recovery(s, 2);

    /* Cancel an in-progress fade after the surface has actually dimmed. */
    atomic_store(&farewell_ms, 2000);
    assert(!xiaotai_ui_set_sleep_timeout(20));
    for (unsigned i = 0; i < 150 && atomic_load(&s->brightness) == 65U; ++i) xiaotai_delay_ms(10);
    assert(atomic_load(&s->brightness) > 0 && atomic_load(&s->brightness) < 65U);
    atomic_store(&s->target_writes, 0);
    atomic_store(&s->fail_target, 1);
    assert(!xiaotai_ui_set_sleep_timeout(0));
    expect_recovery(s, 1);
    atomic_store(&farewell_ms, 0);

    assert(!xiaotai_ui_sleep(0));
    atomic_store(&s->target_writes, 0);
    atomic_store(&s->fail_target, 2);
    xiaotai_ui_activity();
    expect_recovery(s, 2);

    assert(!xiaotai_ui_sleep(0));
    atomic_store(&s->target_writes, 0);
    atomic_store(&s->fail_target, 1000);
    xiaotai_ui_activity();
    for (unsigned i = 0; i < 200 && !atomic_load(&s->target_writes); ++i) xiaotai_delay_ms(10);
    assert(!xiaotai_ui_sleep(0)); /* A newer sleep must cancel a pending asynchronous wake. */
    const unsigned cancelled = atomic_load(&s->target_writes);
    xiaotai_delay_ms(200);
    assert(cancelled && atomic_load(&s->target_writes) == cancelled);

    atomic_store(&s->target_writes, 0);
    xiaotai_ui_activity();
    for (unsigned i = 0; i < 200 && atomic_load(&s->target_writes) < 4; ++i) xiaotai_delay_ms(10);
    xiaotai_delay_ms(250);
    assert(atomic_load(&s->target_writes) == 4 && !xiaotai_ui_awake(0));
    atomic_store(&s->fail_target, 0);
    atomic_store(&s->target_writes, 0);
    xiaotai_ui_activity();
    expect_recovery(s, 0);
}

static void test_engine_layers_nav_power_and_gesture(void)
{
    fake_surface_t surf = {0};
    atomic_store(&s_intent_hits, 0U);
    atomic_store(&s_last_intent_val, 0);
    atomic_store(&s_sleep_events, 0U);
    atomic_store(&s_rejected_events, 0U);
    atomic_store(&s_interaction_events, 0U);

    assert(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);
    xiaotai_ui_reset();
    xiaotai_ui_surface_t desc = make_mono_surface(&surf);
    uint8_t idx = 0xFFU;
    assert(xiaotai_ui_surface_register(&desc, NULL, &idx) == XIAOTAI_OK && idx == 0U);

    /* Configure an unknown theme name to verify graceful refusal + fallback. */
    assert(xiaotai_ui_configure(&(xiaotai_ui_config_t){.theme = "nonexistent"}) == XIAOTAI_OK);

    static const xiaotai_module_t ui_mod = {.name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start};
    static const xiaotai_application_t app = {.name = "fixture", .init = fixture_app_init};
    static const xiaotai_module_t *const mods[] = {&ui_mod};
    static const xiaotai_application_t *const apps[] = {&app};
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 1, .applications = apps, .application_count = 1
    }) == XIAOTAI_OK);

    /* Surface registration after init must fail with INVALID_STATE. */
    assert(xiaotai_ui_surface_register(&desc, NULL, &idx) == XIAOTAI_ERR_INVALID_STATE);

    xiaotai_ui_info_t info;
    assert(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
    assert(info.ready && info.theme_refused && !strcmp(info.theme, "dummy_mono"));

    /* Show LIST page with 2 items, navigate via shared key_gesture -> ui.next -> ui.confirm. */
    static const xiaotai_view_item_t items[] = {
        {.label = "联系人一", .intent = "item.pick", .value = 101},
        {.label = "联系人二", .intent = "item.pick", .value = 202},
    };
    static const xiaotai_view_action_t back_act = {
        .label = "返回", .role = XIAOTAI_ROLE_BACK, .intent = "unhandled.back"
    };
    const xiaotai_view_t page = {
        .kind = XIAOTAI_VIEW_LIST, .id = "contacts", .title = "联系人",
        .flags = XIAOTAI_VIEW_MAY_SLEEP,
        .items = items, .item_count = 2,
        .actions = &back_act, .action_count = 1,
    };
    run_on_owner(show_view_cb, (void *)&page);
    wait_for_presents(&surf, 1U);

    /* Drive shared xiaotai_key_gesture: short click -> ui.next, double click -> ui.confirm,
     * long press -> ui.back (rejected). */
    xiaotai_key_gesture_state_t g;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];
    xiaotai_key_gesture_init(&g, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);

    /* Short click: press at 100, release at 150, settle past double-click window at 500 -> SHORT. */
    assert(xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_PRESSED, 100U, XIAOTAI_KEY_CTX_IDLE, ev, 4) == 0U);
    assert(xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_RELEASED, 150U, XIAOTAI_KEY_CTX_IDLE, ev, 4) == 0U);
    assert(xiaotai_key_gesture_step(&g, 0U, 500U, XIAOTAI_KEY_CTX_IDLE, ev, 4) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_SHORT);
    run_on_owner(post_intent_cb, (void *)XIAOTAI_INTENT_UI_NEXT);
    wait_for_presents(&surf, 2U);

    /* An unconfigured standby double click must not enable a call. */
    assert(xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_PRESSED, 1000U, XIAOTAI_KEY_CTX_IDLE, ev, 4) == 0U);
    assert(xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_RELEASED, 1040U, XIAOTAI_KEY_CTX_IDLE, ev, 4) == 0U);
    assert(xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_PRESSED, 1120U, XIAOTAI_KEY_CTX_IDLE, ev, 4) == 0U);
    assert(xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_RELEASED, 1160U, XIAOTAI_KEY_CTX_IDLE, ev, 4) == 0U);
    /* The ringing double click is still available without a standby shortcut. */
    assert(xiaotai_key_gesture_idle(&g));
    assert(!xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_PRESSED, 1300U, XIAOTAI_KEY_CTX_RINGING, ev, 4));
    assert(!xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_RELEASED, 1340U, XIAOTAI_KEY_CTX_RINGING, ev, 4));
    assert(!xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_PRESSED, 1420U, XIAOTAI_KEY_CTX_RINGING, ev, 4));
    assert(xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_RELEASED, 1460U, XIAOTAI_KEY_CTX_RINGING, ev, 4) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_DOUBLE);
    run_on_owner(post_intent_cb, (void *)XIAOTAI_INTENT_UI_CONFIRM);
    for (unsigned i = 0; i < 100U && atomic_load(&s_intent_hits) == 0U; ++i) xiaotai_delay_ms(10U);
    assert(atomic_load(&s_intent_hits) == 1U);
    assert(atomic_load(&s_last_intent_val) == 202);

    /* Long press (700ms in AI context): press at 2000, hold to 2800 -> LONG_700 -> ui.back (rejected). */
    assert(xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_PRESSED, 2000U, XIAOTAI_KEY_CTX_AI, ev, 4) == 0U);
    assert(xiaotai_key_gesture_step(&g, 0U, 2800U, XIAOTAI_KEY_CTX_AI, ev, 4) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_LONG_700);
    assert(xiaotai_key_gesture_step(&g, XIAOTAI_LIVE_KEY_RELEASED, 2900U, XIAOTAI_KEY_CTX_AI, ev, 4) == 0U);
    run_on_owner(post_intent_cb, (void *)XIAOTAI_INTENT_UI_BACK);
    for (unsigned i = 0; i < 100U && atomic_load(&s_rejected_events) == 0U; ++i) xiaotai_delay_ms(10U);
    assert(atomic_load(&s_rejected_events) >= 1U);
    assert(atomic_load(&s_interaction_events) >= 1U);

    /* Toast layer isolation. */
    const unsigned before_toast = atomic_load(&surf.presents);
    const xiaotai_view_t toast = {.kind = XIAOTAI_VIEW_NOTICE, .layer = XIAOTAI_LAYER_TOAST,
                                  .text = "已保存", .duration_ms = 2000U};
    run_on_owner(show_view_cb, (void *)&toast);
    wait_for_presents(&surf, before_toast + 1U);
    assert(surf.last_frame[0] == 0x55U);

    /* Brightness & explicit sleep/wake power callbacks. */
    assert(xiaotai_ui_set_brightness(0, 65U) == XIAOTAI_OK);
    assert(atomic_load(&surf.brightness) == 65U);
    assert(xiaotai_ui_awake(0));
    assert(xiaotai_ui_sleep(0) == XIAOTAI_OK);
    assert(!xiaotai_ui_awake(0) && atomic_load(&surf.brightness) == 0U);
    assert(xiaotai_ui_wake(0) == XIAOTAI_OK);
    assert(xiaotai_ui_awake(0) && atomic_load(&surf.brightness) == 65U);
    for (unsigned i = 0; i < 100U && atomic_load(&s_sleep_events) < 2U; ++i) xiaotai_delay_ms(10U);
    assert(atomic_load(&s_sleep_events) >= 2U);
    test_backlight_retry(&surf);

    assert(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
    assert(info.shown >= 2U && info.frames >= 3U && info.posted >= 1U && info.rejected >= 1U);

    xiaotai_ui_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&s_sync);
    printf("PASS: engine layers, nav, power, and shared key_gesture\n");
}

static atomic_uint s_call_answer_hits;
static atomic_uint s_call_reject_hits;
static atomic_uint s_notice_cancel_hits;
static atomic_uint s_danger_back_hits;

static void handle_count_intent(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    atomic_fetch_add((atomic_uint *)ctx, 1U);
}

typedef struct {
    xiaotai_view_layer_t layer;
    xiaotai_ui_element_t element;
    uint16_t index;
} tap_host_arg_t;

static void tap_host_cb(void *arg)
{
    const tap_host_arg_t *t = arg;
    assert(s_dummy_host != NULL);
    xiaotai_ui_host_input(s_dummy_host, t->layer, t->element, t->index, XIAOTAI_UI_INPUT_PRESS, 0, NULL);
    xiaotai_ui_host_input(s_dummy_host, t->layer, t->element, t->index, XIAOTAI_UI_INPUT_TAP, 0, NULL);
    xiaotai_ui_host_input(s_dummy_host, t->layer, t->element, t->index, XIAOTAI_UI_INPUT_RELEASE, 0, NULL);
}

static xiaotai_err_t backdrop_app_init(void)
{
    assert(xiaotai_ui_theme_register(&s_dummy_theme) == XIAOTAI_OK);
    assert(xiaotai_intent_handle("call.answer", handle_count_intent, &s_call_answer_hits) == XIAOTAI_OK);
    assert(xiaotai_intent_handle("call.reject", handle_count_intent, &s_call_reject_hits) == XIAOTAI_OK);
    assert(xiaotai_intent_handle("notice.cancel", handle_count_intent, &s_notice_cancel_hits) == XIAOTAI_OK);
    assert(xiaotai_intent_handle("danger.back", handle_count_intent, &s_danger_back_hits) == XIAOTAI_OK);
    return XIAOTAI_OK;
}

static void test_overlay_backdrop_safety(void)
{
    fake_surface_t surf = {0};
    s_dummy_host = NULL;
    atomic_store(&s_call_answer_hits, 0U);
    atomic_store(&s_call_reject_hits, 0U);
    atomic_store(&s_notice_cancel_hits, 0U);
    atomic_store(&s_danger_back_hits, 0U);
    assert(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);

    xiaotai_ui_reset();
    const xiaotai_ui_surface_t desc = make_mono_surface(&surf);
    assert(xiaotai_ui_surface_register(&desc, NULL, NULL) == XIAOTAI_OK);

    static const xiaotai_module_t ui_mod = {
        .name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start
    };
    static const xiaotai_application_t app = {.name = "backdrop_app", .init = backdrop_app_init};
    static const xiaotai_module_t *const mods[] = {&ui_mod};
    static const xiaotai_application_t *const apps[] = {&app};
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 1, .applications = apps, .application_count = 1
    }) == XIAOTAI_OK);

    const xiaotai_view_t base = {.kind = XIAOTAI_VIEW_HOME, .id = "home", .title = "小钛"};
    run_on_owner(show_view_cb, (void *)&base);
    wait_for_presents(&surf, 1U);

    /* 1. Incoming CALL overlay: backdrop tap must NOT reject, explicit actions & UI_BACK work. */
    static const xiaotai_view_action_t call_acts[] = {
        {.label = "接听", .role = XIAOTAI_ROLE_PRIMARY, .style = XIAOTAI_STYLE_POSITIVE, .intent = "call.answer"},
        {.label = "拒接", .role = XIAOTAI_ROLE_BACK, .style = XIAOTAI_STYLE_DESTRUCTIVE, .intent = "call.reject"},
    };
    const xiaotai_view_t call_ov = {
        .kind = XIAOTAI_VIEW_CALL, .layer = XIAOTAI_LAYER_OVERLAY, .id = "call.incoming",
        .title = "视频来电", .actions = call_acts, .action_count = 2,
    };
    run_on_owner(show_view_cb, (void *)&call_ov);
    wait_for_presents(&surf, 2U);

    tap_host_arg_t tap = {.layer = XIAOTAI_LAYER_OVERLAY, .element = XIAOTAI_UI_ELEMENT_OTHER, .index = 0};
    run_on_owner(tap_host_cb, &tap);
    xiaotai_delay_ms(40U);
    assert(atomic_load(&s_call_reject_hits) == 0U);
    assert(atomic_load(&s_call_answer_hits) == 0U);

    /* Explicit answer & reject buttons still work. */
    tap = (tap_host_arg_t){.layer = XIAOTAI_LAYER_OVERLAY, .element = XIAOTAI_UI_ELEMENT_ACTION, .index = 0};
    run_on_owner(tap_host_cb, &tap);
    for (unsigned i = 0; i < 100U && atomic_load(&s_call_answer_hits) == 0U; ++i) xiaotai_delay_ms(5U);
    assert(atomic_load(&s_call_answer_hits) == 1U);
    assert(atomic_load(&s_call_reject_hits) == 0U);

    tap = (tap_host_arg_t){.layer = XIAOTAI_LAYER_OVERLAY, .element = XIAOTAI_UI_ELEMENT_ACTION, .index = 1};
    run_on_owner(tap_host_cb, &tap);
    for (unsigned i = 0; i < 100U && atomic_load(&s_call_reject_hits) == 0U; ++i) xiaotai_delay_ms(5U);
    assert(atomic_load(&s_call_reject_hits) == 1U);

    /* Physical UI_CONFIRM answers; UI_NEXT/PREVIOUS do not mis-fire; UI_BACK still rejects. */
    run_on_owner(post_intent_cb, (void *)XIAOTAI_INTENT_UI_CONFIRM);
    for (unsigned i = 0; i < 100U && atomic_load(&s_call_answer_hits) < 2U; ++i) xiaotai_delay_ms(5U);
    assert(atomic_load(&s_call_answer_hits) == 2U);
    assert(atomic_load(&s_call_reject_hits) == 1U);

    run_on_owner(post_intent_cb, (void *)XIAOTAI_INTENT_UI_NEXT);
    run_on_owner(post_intent_cb, (void *)XIAOTAI_INTENT_UI_PREVIOUS);
    xiaotai_delay_ms(40U);
    assert(atomic_load(&s_call_answer_hits) == 2U);
    assert(atomic_load(&s_call_reject_hits) == 1U);

    run_on_owner(post_intent_cb, (void *)XIAOTAI_INTENT_UI_BACK);
    for (unsigned i = 0; i < 100U && atomic_load(&s_call_reject_hits) < 2U; ++i) xiaotai_delay_ms(5U);
    assert(atomic_load(&s_call_reject_hits) == 2U);

    /* 1b. CALL overlay with a non-DESTRUCTIVE BACK action: backdrop tap still must NOT fire
     * (independently exercises the XIAOTAI_VIEW_CALL guard in dismiss_overlay_backdrop). */
    static const xiaotai_view_action_t call_non_destructive[] = {
        {.label = "接听", .role = XIAOTAI_ROLE_PRIMARY, .style = XIAOTAI_STYLE_POSITIVE, .intent = "call.answer"},
        {.label = "拒接", .role = XIAOTAI_ROLE_BACK, .intent = "call.reject"},
    };
    const xiaotai_view_t call_ov_plain = {
        .kind = XIAOTAI_VIEW_CALL, .layer = XIAOTAI_LAYER_OVERLAY, .id = "call.incoming.plain",
        .title = "语音来电", .actions = call_non_destructive, .action_count = 2,
    };
    const unsigned before_call_plain = atomic_load(&surf.presents);
    run_on_owner(show_view_cb, (void *)&call_ov_plain);
    wait_for_presents(&surf, before_call_plain + 1U);

    tap = (tap_host_arg_t){.layer = XIAOTAI_LAYER_OVERLAY, .element = XIAOTAI_UI_ELEMENT_OTHER, .index = 0};
    run_on_owner(tap_host_cb, &tap);
    xiaotai_delay_ms(40U);
    assert(atomic_load(&s_call_reject_hits) == 2U);

    /* 2. Non-call NOTICE overlay with DESTRUCTIVE BACK action: backdrop tap must NOT trigger it. */
    static const xiaotai_view_action_t danger_acts[] = {
        {.label = "销毁", .role = XIAOTAI_ROLE_BACK, .style = XIAOTAI_STYLE_DESTRUCTIVE, .intent = "danger.back"},
    };
    const xiaotai_view_t danger_ov = {
        .kind = XIAOTAI_VIEW_NOTICE, .layer = XIAOTAI_LAYER_OVERLAY, .id = "danger.ov",
        .title = "危险", .actions = danger_acts, .action_count = 1,
    };
    const unsigned before_danger = atomic_load(&surf.presents);
    run_on_owner(show_view_cb, (void *)&danger_ov);
    wait_for_presents(&surf, before_danger + 1U);

    tap = (tap_host_arg_t){.layer = XIAOTAI_LAYER_OVERLAY, .element = XIAOTAI_UI_ELEMENT_OTHER, .index = 0};
    run_on_owner(tap_host_cb, &tap);
    xiaotai_delay_ms(40U);
    assert(atomic_load(&s_danger_back_hits) == 0U);

    /* 3. Normal NOTICE overlay with non-destructive BACK action: backdrop tap still dismisses. */
    static const xiaotai_view_action_t notice_acts[] = {
        {.label = "取消", .role = XIAOTAI_ROLE_BACK, .intent = "notice.cancel"},
    };
    const xiaotai_view_t notice_ov = {
        .kind = XIAOTAI_VIEW_NOTICE, .layer = XIAOTAI_LAYER_OVERLAY, .id = "notice.ov",
        .title = "提示", .actions = notice_acts, .action_count = 1,
    };
    const unsigned before_notice = atomic_load(&surf.presents);
    run_on_owner(show_view_cb, (void *)&notice_ov);
    wait_for_presents(&surf, before_notice + 1U);

    tap = (tap_host_arg_t){.layer = XIAOTAI_LAYER_OVERLAY, .element = XIAOTAI_UI_ELEMENT_OTHER, .index = 0};
    run_on_owner(tap_host_cb, &tap);
    for (unsigned i = 0; i < 100U && atomic_load(&s_notice_cancel_hits) == 0U; ++i) xiaotai_delay_ms(5U);
    assert(atomic_load(&s_notice_cancel_hits) == 1U);

    xiaotai_ui_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&s_sync);
    printf("PASS: overlay backdrop safety\n");
}

int main(void)
{
    test_surface_validation();
    test_default_task_priorities();
    test_engine_layers_nav_power_and_gesture();
    test_overlay_backdrop_safety();
    return 0;
}
