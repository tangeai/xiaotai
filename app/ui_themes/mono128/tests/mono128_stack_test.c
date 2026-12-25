// SPDX-License-Identifier: MIT
/* Unsanitized host stack-budget test for mono128 owner-timer rendering
 * (XIAOTAI_UI_TASK=0, XIAOTAI_UI_OWNER_FRAME_WORKSPACE=1). Verifies zero UI
 * task creation, shared owner-frame workspace reuse, and peak stack strictly
 * within XIAOTAI_FRAMEWORK_HANDLER_STACK_BYTES (3072 B). */
#include "host_stack.h"
#include "mono_theme_private.h"
#include "ui_internal.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/os.h"
#include "xiaotai/theme_mono128.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_owner_frame.h"
#include "xiaotai/ui_surface.h"

#include <assert.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

_Static_assert(!XIAOTAI_UI_TASK, "stack test must use owner-timer mode");

static atomic_uint s_time_ms = 1000;
static xiaotai_timer_fn_t s_timer_fn;
static void *s_timer_ctx;
static uint32_t s_timer_due, s_timer_serial;
static xiaotai_signal_t s_sync;
static unsigned s_writes;
static size_t s_peak;
static bool s_reject_next;
static uint32_t s_fingerprint = UINT32_C(2166136261);

static union {
    struct {
        xiaotai_view_item_t items[XIAOTAI_VIEW_ITEMS_MAX];
        xiaotai_view_action_t actions[XIAOTAI_VIEW_ACTIONS_MAX];
        xiaotai_view_field_t fields[XIAOTAI_VIEW_FIELDS_MAX];
    };
    uint8_t pixels[XIAOTAI_THEME_MONO128_FRAME_BYTES];
} s_shared;
static bool s_publishing;

static uint8_t *offer_frame(size_t bytes)
{
    assert(xiaotai_on_owner());
    return !s_publishing && bytes == sizeof(s_shared.pixels) ? s_shared.pixels : NULL;
}

static xiaotai_err_t app_init(void)
{
    assert(xiaotai_ui_owner_frame_offer(offer_frame) == XIAOTAI_OK);
    assert(xiaotai_ui_owner_frame_offer(offer_frame) == XIAOTAI_ERR_INVALID_STATE);
    return xiaotai_engine_theme_mono128_init();
}

int64_t __wrap_xiaotai_time_us(void) { return (int64_t)atomic_load(&s_time_ms) * 1000; }

xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t delay, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    assert(xiaotai_on_owner() && !s_timer_fn);
    s_timer_due = atomic_load(&s_time_ms) + delay;
    s_timer_fn = fn;
    s_timer_ctx = ctx;
    *id = ++s_timer_serial;
    return XIAOTAI_OK;
}

void __wrap_xiaotai_timer_cancel(uint32_t id)
{
    assert(xiaotai_on_owner());
    if (id == s_timer_serial) s_timer_fn = NULL;
}

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *, xiaotai_task_t *);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *out)
{
    assert(strcmp(cfg->name, "xt_ui") && "owner-timer mono128 display must not create xt_ui task");
    return __real_xiaotai_task_create(cfg, out);
}

static int surf_present(void *ctx, const xiaotai_ui_surface_rect_t *area, const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    assert(xiaotai_on_owner() && !area->x && !area->y && area->width == 128 && area->height == 64);
    const uint8_t *frame = src->pixels;
    assert(frame && (frame[128] & (1U << 5U))); /* header separator line */
    assert(frame == s_shared.pixels && frame == xiaotai_ui_host_owner_frame(&ui_display_at(0)->host));
    ++s_writes;
    if (s_reject_next) {
        s_reject_next = false;
        return XIAOTAI_UI_SURFACE_ERR_FAIL;
    }
    for (size_t i = 0; i < XIAOTAI_THEME_MONO128_FRAME_BYTES; ++i)
        s_fingerprint = (s_fingerprint ^ frame[i]) * UINT32_C(16777619);
    return XIAOTAI_UI_SURFACE_OK;
}

typedef struct {
    void (*fn)(void *);
    void *ctx;
} job_t;

static void job_runner(void *opaque)
{
    const job_t job = *(const job_t *)opaque;
    job.fn(job.ctx);
    xiaotai_signal_give(&s_sync);
}

static void run(void (*fn)(void *), void *ctx)
{
    job_t job = {fn, ctx};
    assert(xiaotai_run(job_runner, &job) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_sync, 5000U));
}

static void fire(void *ctx)
{
    (void)ctx;
    assert(s_timer_fn && (int32_t)(atomic_load(&s_time_ms) - s_timer_due) >= 0);
    xiaotai_timer_fn_t pending = s_timer_fn;
    s_timer_fn = NULL;
    pending(s_timer_ctx);
}

static void measure(void *arg)
{
    const char *name = arg;
    size_t used = 0;
    assert(xiaotai_host_stack_measure(fire, NULL, &used));
    printf("mono owner %s: %zu / %u bytes\n", name, used, XIAOTAI_FRAMEWORK_HANDLER_STACK_BYTES);
    if (used > s_peak) s_peak = used;
    assert(used <= XIAOTAI_FRAMEWORK_HANDLER_STACK_BYTES);
}

static void show(void *arg)
{
    xiaotai_view_t view = *(const xiaotai_view_t *)arg;
    if (view.item_count) {
        memcpy(s_shared.items, view.items, view.item_count * sizeof(*view.items));
        view.items = s_shared.items;
    }
    if (view.action_count) {
        memcpy(s_shared.actions, view.actions, view.action_count * sizeof(*view.actions));
        view.actions = s_shared.actions;
    }
    if (view.field_count) {
        memcpy(s_shared.fields, view.fields, view.field_count * sizeof(*view.fields));
        view.fields = s_shared.fields;
    }
    s_publishing = true;
    assert(!xiaotai_ui_host_owner_frame(&ui_display_at(0)->host));
    xiaotai_view_show(&view);
    assert(!ui_render_scene(ui_display_at(0)));
    s_publishing = false;
}

static void verify_frames(void *unused)
{
    (void)unused;
    ui_display_t *d = ui_display_at(0);
    uint8_t before[XIAOTAI_THEME_MONO128_FRAME_BYTES];
    memcpy(before, d->frame.last, sizeof(before));
    assert(sizeof(mono_state_t) < XIAOTAI_THEME_MONO128_FRAME_BYTES);
    assert(d->frame.owner_workspace_bytes == sizeof(before));
    s_publishing = true;
    assert(!ui_render_scene(d));
    xiaotai_ui_capture_t blocked = {0};
    assert(ui_frame_capture(d, &blocked) == XIAOTAI_ERR_INVALID_STATE && !blocked.pixels);
    s_publishing = false;

    xiaotai_ui_capture_t shot = {0};
    const unsigned sent = s_writes;
    assert(ui_frame_capture(d, &shot) == XIAOTAI_OK);
    assert(shot.size == sizeof(before) && shot.pixels != d->frame.last &&
           !memcmp(shot.pixels, before, sizeof(before)));
    assert(s_writes == sent);

    const xiaotai_view_t next = {.kind = XIAOTAI_VIEW_HOME, .id = "later", .title = "设备"};
    xiaotai_view_show(&next);
    s_reject_next = true;
    fire(NULL);
    assert(s_writes == sent + 1U && d->frame.fault);
    assert(!memcmp(d->frame.last, before, sizeof(before)) && !memcmp(shot.pixels, before, sizeof(before)));
    assert(xiaotai_ui_refresh(0) == XIAOTAI_OK);
    fire(NULL);
    assert(s_writes == sent + 2U && !d->frame.fault);
    assert(memcmp(d->frame.last, before, sizeof(before)) && !memcmp(shot.pixels, before, sizeof(before)));
    xiaotai_ui_capture_free(&shot);
}

int main(void)
{
    static const char *const servers[] = {"clock.fixture.invalid"};
    assert(xiaotai_clock_init(&(xiaotai_clock_config_t){.servers = servers, .server_count = 1}) == XIAOTAI_OK);
    assert(xiaotai_clock_set_unix_ms(1767270845000LL) == XIAOTAI_OK);

    const xiaotai_ui_surface_t desc = {
        .version = XIAOTAI_UI_SURFACE_VERSION,
        .size = sizeof(desc),
        .width = 128,
        .height = 64,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB,
        .mode = XIAOTAI_UI_SURFACE_FULL,
        .ops = {.present = surf_present},
    };
    xiaotai_ui_reset();
    assert(xiaotai_ui_surface_register(&desc, NULL, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);

    static const xiaotai_module_t engine = {.name = "ui", .init = xiaotai_engine_ui_init,
                                            .start = xiaotai_engine_ui_start};
    static const xiaotai_application_t app = {.name = "fixture", .init = app_init};
    static const xiaotai_module_t *const modules[] = {&engine};
    static const xiaotai_application_t *const apps[] = {&app};
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = modules, .module_count = 1, .applications = apps, .application_count = 1
    }) == XIAOTAI_OK);

    static const char long_cn[] = "这是一段很长的联系人备注文字要在单色屏幕上滚动显示并保持字形边界完整";
    static const xiaotai_view_item_t contacts[] = {
        {.label = long_cn, .intent = "contact.show"}, {.label = "菜单", .intent = "menu.show"},
        {.label = "绑定", .intent = "bind.show"}, {.label = "设置", .intent = "settings.show"},
    };
    static const xiaotai_view_action_t actions[] = {
        {.label = "双击继续", .role = XIAOTAI_ROLE_PRIMARY, .intent = "continue"},
        {.label = "单击下一项", .role = XIAOTAI_ROLE_AUX, .intent = "next"},
        {.label = "长按返回", .role = XIAOTAI_ROLE_BACK, .intent = "back"},
    };
    static const xiaotai_view_field_t digit = {.kind = XIAOTAI_FIELD_DIGITS, .flags = XIAOTAI_FIELD_MASKED,
        .label = "密码", .intent = "edit", .text = "1234567890123456", .max = 16};
    static const xiaotai_view_field_t fields[] = {
        {.kind = XIAOTAI_FIELD_STEPPER, .label = "增益", .intent = "set", .text = "分贝", .value = INT32_MIN},
        {.kind = XIAOTAI_FIELD_STEPPER, .label = "音量", .intent = "set", .text = "%", .value = 85},
        {.kind = XIAOTAI_FIELD_SWITCH, .label = "声音开关", .intent = "toggle", .value = 1},
    };
    xiaotai_view_t cases[] = {
        {.kind = XIAOTAI_VIEW_HOME, .id = "home", .title = "小钛", .items = contacts, .item_count = 4},
        {.kind = XIAOTAI_VIEW_LIST, .id = "list", .title = "联系人", .items = contacts, .item_count = 4},
        {.kind = XIAOTAI_VIEW_TALK, .id = "talk", .title = "AI对话", .phase = XIAOTAI_TALK_SPEAKING,
         .status = "正在回答", .text = long_cn, .timer_mode = XIAOTAI_TIMER_ELAPSED, .timer_s = 61},
        {.kind = XIAOTAI_VIEW_CALL, .id = "call", .title = "设备通话", .subtitle = long_cn, .text = "来电",
         .timer_mode = XIAOTAI_TIMER_ELAPSED, .timer_s = 6001, .actions = actions, .action_count = 3},
        {.kind = XIAOTAI_VIEW_CODE, .id = "code", .title = "设备绑定", .subtitle = "微信搜索小钛",
         .text = "123456", .timer_mode = XIAOTAI_TIMER_REMAINING, .timer_s = INT32_MAX},
        {.kind = XIAOTAI_VIEW_NOTICE, .id = "notice", .title = "无线网络", .text = long_cn,
         .subtitle = long_cn, .status = "192.168.6.1", .actions = actions, .action_count = 3},
        {.kind = XIAOTAI_VIEW_PROGRESS, .id = "progress", .title = "联网模块", .text = long_cn,
         .flags = XIAOTAI_VIEW_PERCENT, .progress = 99, .actions = actions, .action_count = 3},
        {.kind = XIAOTAI_VIEW_CLOCK, .id = "clock", .title = "时间"},
        {.kind = XIAOTAI_VIEW_FORM, .id = "digits", .title = "房间密码", .fields = &digit,
         .field_count = 1, .actions = actions, .action_count = 3},
        {.kind = XIAOTAI_VIEW_FORM, .id = "fields", .title = "设置", .fields = fields, .field_count = 3},
    };
    const xiaotai_view_t toast = {.kind = XIAOTAI_VIEW_NOTICE, .layer = XIAOTAI_LAYER_TOAST,
                                  .text = "操作未执行", .duration_ms = 1500};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        atomic_store(&s_time_ms, (uint32_t)(2000U + i * 1000U));
        const unsigned before = s_writes;
        run(show, &cases[i]);
        run(measure, (void *)cases[i].id);
        assert(s_writes > before);
        if (i == 1) {
            run(show, (void *)&toast);
            run(measure, "list+toast");
            assert(s_writes > before + 1U);
        }
    }

    xiaotai_ui_info_t info;
    assert(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK && info.ready && info.owner_timer);
    run(verify_frames, NULL);
    printf("mono owner sent fingerprint: %08x\n", (unsigned)s_fingerprint);
    printf("mono owner peak: %zu / %u bytes\n", s_peak, XIAOTAI_FRAMEWORK_HANDLER_STACK_BYTES);
    xiaotai_ui_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&s_sync);
    return 0;
}
