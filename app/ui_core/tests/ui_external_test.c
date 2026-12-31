// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "ui_internal.h"
#include "xiaotai_mem_host.h"
#include <assert.h>
#include <string.h>

static int present(void *ctx, const xiaotai_ui_surface_rect_t *area, const xiaotai_ui_surface_buffer_t *src);
static xiaotai_ui_surface_t surface = {
    .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(surface), .width = 64, .height = 64,
    .strip_rows = 16, .mode = XIAOTAI_UI_SURFACE_PARTIAL, .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
    .ops.present = present,
};

#if XIAOTAI_UI_LVGL
#include <pthread.h>
#include <stdatomic.h>
#include "lvgl.h"

static bool fail_start, failed_read, fail_binding;
static atomic_bool fail_barrier_rearm, delay_barrier_start, barrier_armed_once;
static atomic_uint barrier_rearm_failed;
static xiaotai_timer_fn_t barrier_fn;

xiaotai_err_t __real_xiaotai_task_borrow_current(xiaotai_task_t *);
xiaotai_err_t __wrap_xiaotai_task_borrow_current(xiaotai_task_t *task)
{
    return fail_binding ? XIAOTAI_ERR_BUSY : __real_xiaotai_task_borrow_current(task);
}

xiaotai_err_t __real_xiaotai_timer_start(uint32_t delay_ms, xiaotai_timer_fn_t handler, void *ctx, uint32_t *id);
xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t delay_ms, xiaotai_timer_fn_t handler, void *ctx, uint32_t *id)
{
    if ((atomic_load(&fail_barrier_rearm) || atomic_load(&delay_barrier_start)) &&
        delay_ms == XIAOTAI_UI_VIDEO_POLL_MS && !ctx) {
        if (!atomic_exchange(&barrier_armed_once, true)) {
            barrier_fn = handler;
            if (atomic_load(&delay_barrier_start)) delay_ms = 5000U;
        } else if (handler == barrier_fn && atomic_load(&fail_barrier_rearm)) {
            atomic_fetch_add(&barrier_rearm_failed, 1U);
            return XIAOTAI_ERR_NO_MEM;
        }
    }
    return __real_xiaotai_timer_start(delay_ms, handler, ctx, id);
}

static unsigned reads, frames, lights, sleeps, starts, stops;
static xiaotai_ui_pointer_sample_t sample;
static xiaotai_signal_t reporting, resume, timed_out;
static atomic_bool returned;
static xiaotai_task_t bound;

static void forbidden(void)
{
    assert(xiaotai_ui_sleep(0) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_wake(0) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_set_brightness(0, 30) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_external_step(1) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_external_close() == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_engine_ui_start();
}

static int light(void *ctx, uint8_t level)
{
    (void)ctx;
    (void)level;
    assert(xiaotai_task_is_current(&bound));
    ++lights;
    forbidden();
    return 0;
}

static xiaotai_err_t read_sample(void *ctx, xiaotai_ui_pointer_sample_t *out)
{
    assert(ctx == &reads && xiaotai_task_is_current(&bound));
    forbidden();
    ++reads;
    *out = sample;
    return failed_read ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static int match(const xiaotai_ui_surface_t *s) { return s->width == 64; }

static xiaotai_err_t start(const xiaotai_ui_host_t *host, void **state)
{
    assert(xiaotai_task_is_current(&bound));
    forbidden();
    ++starts;
    lv_obj_t *screen = lv_display_get_screen_active(xiaotai_ui_host_root(host));
    lv_obj_t *image = lv_image_create(screen);
    assert(image && !xiaotai_ui_host_video_region(host, image));
    if (fail_start) return XIAOTAI_ERR_NO_MEM;
    *state = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(unsigned));
    assert(*state);
    return XIAOTAI_OK;
}

static void stop(void *state)
{
    assert(xiaotai_task_is_current(&bound) && atomic_load(&returned));
    forbidden();
    ++stops;
    xiaotai_mem_free(state);
}

static void render(void *state, const xiaotai_ui_scene_t *scene)
{
    (void)scene;
    assert(state && xiaotai_task_is_current(&bound));
    forbidden();
}

static void sleep_theme(void *state, bool asleep)
{
    (void)asleep;
    assert(state && xiaotai_task_is_current(&bound));
    ++sleeps;
    forbidden();
}

static void report(void *state, char *line, size_t capacity)
{
    (void)line;
    (void)capacity;
    assert(xiaotai_on_owner() && !ui_driver_context(ui_display_at(0)));
    forbidden();
    xiaotai_signal_give(&reporting);
    assert(xiaotai_signal_take(&resume, 5000));
    assert(!stops && *(unsigned *)state == 0);
    atomic_store(&returned, true);
}

static xiaotai_err_t init(void)
{
    static const xiaotai_theme_t theme = {
        .name = "external", .backend = XIAOTAI_UI_BACKEND_LVGL, .match = match,
        .start = start, .stop = stop, .report = report, .sleep = sleep_theme, .render = render,
    };
    assert(!xiaotai_engine_ui_init());
    return xiaotai_ui_theme_register(&theme);
}

static void boot(void)
{
    static const xiaotai_module_t ui = {.name = "ui", .init = init, .start = xiaotai_engine_ui_start};
    const xiaotai_module_t *mods[] = {&ui};
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){.modules = mods, .module_count = 1}));
    xiaotai_ui_info_t info;
    assert(!xiaotai_ui_inspect(0, &info) && !info.ready);
    xiaotai_engine_ui_start();
    xiaotai_engine_ui_start();
    assert(!xiaotai_ui_inspect(0, &info) && info.ready == !fail_start && !info.owner_timer);
}

static void reply(void *ctx, const char *text) { (void)ctx; (void)text; }
static const xiaotai_reply_t out = {.write = reply};

static void *console(void *unused)
{
    (void)unused;
    assert(!ui_driver_context(ui_display_at(0)));
    forbidden();
    assert(xiaotai_command_run("AT+UI SLEEP", &out, 2000) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_command_run("AT+UI PERF", &out, 6000));
    return NULL;
}

static void *waiter(void *unused)
{
    (void)unused;
    size_t count = 1;
    xiaotai_ui_control_t row = {.width = 99};
    assert(xiaotai_ui_controls(0, &row, 1, &count, 5) == XIAOTAI_ERR_TIMEOUT && !count);
    xiaotai_ui_capture_t capture;
    assert(xiaotai_ui_capture(0, &capture, 5) == XIAOTAI_ERR_TIMEOUT && !capture.pixels);
    xiaotai_signal_give(&timed_out);
    assert(xiaotai_ui_controls(0, NULL, 0, &count, 4000) == XIAOTAI_ERR_INVALID_STATE);
    assert(row.width == 99 && !capture.pixels);
    assert(xiaotai_ui_refresh(0) == XIAOTAI_ERR_INVALID_STATE && !xiaotai_ui_awake(0));
    assert(xiaotai_ui_tap(0, 2, 2) == XIAOTAI_ERR_INVALID_STATE);
    assert(!stops);
    xiaotai_signal_give(&resume);
    return NULL;
}

static void noop(void *ctx) { (void)ctx; }

static bool pending(void *ctx) { (void)ctx; return false; }
static bool paint(void *ctx, const xiaotai_ui_draw_target_t *target,
                  uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    (void)ctx; (void)target; (void)x; (void)y; (void)w; (void)h;
    return false;
}

static const xiaotai_ui_video_source_t source = {.pending = pending, .paint = paint};

static void video_owner(void *ctx)
{
    assert(xiaotai_on_owner());
    size_t count = 0;
    assert(xiaotai_ui_controls(0, NULL, 0, &count, 500) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_ui_video_set(0, &source, 12));
    assert(xiaotai_ui_video_set(0, &source, 11) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_ui_video_clear(0, 11);
    xiaotai_signal_give(ctx);
}

static void batch(void)
{
    assert(xiaotai_ui_external_step(9) == XIAOTAI_ERR_INVALID_ARG && !reads);
    assert(!xiaotai_ui_external_step(0) && !reads && frames);
    assert(!xiaotai_ui_external_step(8) && reads == 8);
    for (unsigned i = 0; i < 3; ++i) {
        sample = (xiaotai_ui_pointer_sample_t){.pressed = true, .x = 12, .y = 14};
        assert(!xiaotai_ui_external_step(1));
        sample = (xiaotai_ui_pointer_sample_t){.pressed = i == 1, .x = 64};
        failed_read = i == 0;
        assert(!xiaotai_ui_external_step(1));
        failed_read = false;
        const ui_touch_state_t *t = ui_display_at(0)->touch;
        assert(t->queued == 1 && !t->queue[0].down && t->queue[0].cancelled == (i != 2));
        assert(t->queue[0].x == 12 && t->queue[0].y == 14);
    }
    assert(reads == 14);
    sample = (xiaotai_ui_pointer_sample_t){.pressed = true, .x = 2, .y = 7};
    assert(!xiaotai_ui_external_step(1));
    sample.x = 44;
    assert(!xiaotai_ui_external_step(1));
    sample = (xiaotai_ui_pointer_sample_t){0};
    assert(!xiaotai_ui_external_step(1));
    assert(!ui_display_at(0)->pointer.down && ui_display_at(0)->pointer.point.x == 44);

    assert(xiaotai_ui_video_set(0, &source, 1) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_signal_t done;
    assert(!xiaotai_signal_init(&done));
    assert(!xiaotai_run(video_owner, &done) && xiaotai_signal_take(&done, 2000));
    xiaotai_signal_deinit(&done);
    assert(!xiaotai_ui_external_step(0));
    xiaotai_ui_info_t info;
    assert(!xiaotai_ui_inspect(0, &info) && info.video_stale == 2);
    assert(ui_display_at(0)->scene.video);
}

static void concurrent_close(void)
{
    assert(!xiaotai_signal_init(&reporting) && !xiaotai_signal_init(&resume));
    assert(!xiaotai_signal_init(&timed_out));
    pthread_t command, reader;
    const unsigned before = lights;
    assert(!pthread_create(&command, NULL, console, NULL));
    assert(xiaotai_signal_take(&reporting, 5000));
    assert(lights == before && sleeps == 2);
    assert(!pthread_create(&reader, NULL, waiter, NULL));
    assert(xiaotai_signal_take(&timed_out, 2000));
    while (!ui_diag_pending(ui_display_at(0))) xiaotai_delay_ms(1);
    while (xiaotai_run(noop, NULL) == XIAOTAI_OK) {}
    assert(!xiaotai_ui_external_close());
    assert(!pthread_join(reader, NULL) && !pthread_join(command, NULL));
    assert(stops == 1 && lights == before);
    assert(xiaotai_command_run("AT+UI PERF", &out, 2000) != XIAOTAI_OK);
    assert(xiaotai_ui_external_register(&surface, NULL) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_ui_external_close());
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&reporting);
    xiaotai_signal_deinit(&resume);
    xiaotai_signal_deinit(&timed_out);
}

static void signal_done(void *ctx) { xiaotai_signal_give(ctx); }

static void *stop_framework_once_closing(void *unused)
{
    (void)unused;
    xiaotai_ui_info_t info;
    for (unsigned i = 0; i < 2000U; ++i) {
        if (xiaotai_ui_inspect(0, &info) != XIAOTAI_OK) break;
        xiaotai_delay_ms(1);
    }
    xiaotai_framework_reset();
    return NULL;
}

static void barrier_rearm_failure_close(void)
{
    const unsigned stops_before = stops;
    atomic_store(&fail_barrier_rearm, true);
    atomic_store(&delay_barrier_start, false);
    atomic_store(&barrier_armed_once, false);
    atomic_store(&barrier_rearm_failed, 0U);
    barrier_fn = NULL;
    assert(!xiaotai_ui_external_register(&surface, NULL));
    boot();
    for (unsigned i = 0; i < 400U && !atomic_load(&barrier_rearm_failed); ++i) xiaotai_delay_ms(5);
    assert(atomic_load(&barrier_rearm_failed) >= 1U);
    /* Synchronize with owner task so owner_barrier() has completed its failure path. */
    xiaotai_signal_t sync;
    assert(!xiaotai_signal_init(&sync));
    assert(!xiaotai_run(signal_done, &sync) && xiaotai_signal_take(&sync, 2000));
    xiaotai_signal_deinit(&sync);
    assert(!xiaotai_ui_external_close());
    atomic_store(&fail_barrier_rearm, false);
    assert(stops == stops_before + 1U);
    xiaotai_framework_reset();
    /* No leaked accesses pin: a fresh register/close cycle works immediately. */
    assert(!xiaotai_ui_external_register(&surface, NULL));
    assert(!xiaotai_ui_external_close());
}

static void barrier_framework_stop_during_close(void)
{
    const unsigned stops_before = stops;
    atomic_store(&fail_barrier_rearm, false);
    atomic_store(&delay_barrier_start, true);
    atomic_store(&barrier_armed_once, false);
    barrier_fn = NULL;
    assert(!xiaotai_ui_external_register(&surface, NULL));
    boot();
    pthread_t stopper;
    assert(!pthread_create(&stopper, NULL, stop_framework_once_closing, NULL));
    assert(!xiaotai_ui_external_close());
    assert(!pthread_join(stopper, NULL));
    atomic_store(&delay_barrier_start, false);
    assert(stops == stops_before + 1U);
    assert(!xiaotai_ui_external_register(&surface, NULL));
    assert(!xiaotai_ui_external_close());
}

static void lifecycle(void)
{
    assert(!xiaotai_task_borrow_current(&bound));
    surface.ops.set_backlight = light;
    fail_binding = true;
    assert(xiaotai_ui_external_register(&surface, NULL) == XIAOTAI_ERR_BUSY);
    assert(!xiaotai_ui_external_close() && !lights && !frames);
    fail_binding = false;
    assert(!xiaotai_ui_external_register(&surface, NULL));
    assert(xiaotai_ui_surface_register(&surface, NULL, NULL) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_external_register(&surface, NULL) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_external_step(0) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_ui_external_close());
    assert(!xiaotai_ui_external_register(&surface, NULL));
    xiaotai_mem_host_fail_nth(1);
    assert(xiaotai_engine_ui_init() == XIAOTAI_ERR_NO_MEM);
    assert(!xiaotai_ui_external_close());
    fail_start = true;
    assert(!xiaotai_ui_external_register(&surface, NULL));
    boot();
    assert(starts == 1 && !lights && !stops);
    assert(xiaotai_ui_external_step(0) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_ui_external_close());
    xiaotai_framework_reset();
    fail_start = false;
    surface.flags = XIAOTAI_UI_SURFACE_HAS_TOUCH | XIAOTAI_UI_SURFACE_DIMMABLE;
    xiaotai_ui_pointer_ops_t ops = {.read = read_sample, .ctx = &reads};
    assert(!xiaotai_ui_external_register(&surface, &ops));
    ops.read = NULL;
    surface.flags = 0;
    boot();
    assert(starts == 2 && lights == 1 && !reads);
    assert(!xiaotai_ui_sleep(0) && !xiaotai_ui_wake(0) && !xiaotai_ui_set_brightness(0, 50));
    size_t count;
    assert(xiaotai_ui_controls(0, NULL, 0, &count, 2000) == XIAOTAI_ERR_INVALID_STATE);
    batch();
    concurrent_close();
    assert(!xiaotai_ui_external_register(&surface, NULL));
    boot();
    assert(xiaotai_ui_external_step(1) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_framework_reset();
    assert(!xiaotai_ui_external_close() && stops == 2);
    barrier_rearm_failure_close();
    barrier_framework_stop_during_close();
}
#endif

static int present(void *ctx, const xiaotai_ui_surface_rect_t *area, const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    (void)area;
    (void)src;
#if XIAOTAI_UI_LVGL
    assert(xiaotai_task_is_current(&bound));
    ++frames;
    forbidden();
#endif
    return 0;
}

int main(void)
{
    assert(xiaotai_ui_external_register(NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    surface.flags = XIAOTAI_UI_SURFACE_HAS_TOUCH;
    assert(xiaotai_ui_external_register(&surface, NULL) == XIAOTAI_ERR_INVALID_ARG);
    surface.flags = 0;
    surface.mode = XIAOTAI_UI_SURFACE_DIRECT;
    assert(xiaotai_ui_external_register(&surface, NULL) == XIAOTAI_ERR_NOT_SUPPORTED);
    surface.mode = XIAOTAI_UI_SURFACE_PARTIAL;
    assert(!xiaotai_ui_surface_register(&surface, NULL, NULL));
    assert(xiaotai_ui_external_register(&surface, NULL) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_external_close() == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_ui_reset();
#if XIAOTAI_UI_LVGL
    lifecycle();
#else
    assert(xiaotai_ui_external_register(&surface, NULL) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_ui_external_step(0) == XIAOTAI_ERR_INVALID_STATE);
#endif
    assert(!xiaotai_ui_external_close());
    return 0;
}
