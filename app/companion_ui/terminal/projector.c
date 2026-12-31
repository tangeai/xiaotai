// SPDX-License-Identifier: MIT
#include "companion_terminal.h"
#include "companion_ui_internal.h"
#include "render_context.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_theme.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/companion_ui.h"
#include "xiaotai/theme_lcd480.h"
#include <string.h>

/* The foreground task lends each input batch to one owner job. Its completion
 * fences the projected revision and video binding before any drawing. */
enum { INPUT_BUDGET = XIAOTAI_UI_EXTERNAL_MAX_READS };
static struct {
    xiaotai_application_t pages;
    xiaotai_live_display_t input;
    xiaotai_ui_snapshot_t snapshot;
    xiaotai_live_input_t samples[INPUT_BUDGET];
    xiaotai_err_t errors[INPUT_BUDGET];
    unsigned count, cursor;
    uint32_t epoch;
    xiaotai_signal_t request, done;
    bool scheduled, stopping;
#if COMPANION_VIDEO
    terminal_video_t frame;
#endif
    bool installed, touch, keyed;
} panel;

static void project(void);
#if COMPANION_VIDEO
static void unbind(void);
#endif

/* Retain the application's owner scope even with a full ordinary job
 * queue. A one-shot timer releases its slot before entering this handler. */
static void on_owner(void *ctx)
{
    (void)ctx;
    const bool requested = xiaotai_signal_take(&panel.request, 0);
    if (requested && panel.stopping) {
#if COMPANION_VIDEO
        unbind();
#endif
    } else {
        uint32_t timer;
        (void)xiaotai_timer_start(XIAOTAI_UI_VIDEO_POLL_MS, on_owner, NULL, &timer);
        if (!requested) return;
        project();
    }
    xiaotai_signal_give(&panel.done);
}

static bool synchronize(bool stopping)
{
    if (!panel.scheduled || !xiaotai_framework_active()) return false;
    panel.stopping = stopping;
    xiaotai_signal_give(&panel.request);
    return xiaotai_signal_take(&panel.done, XIAOTAI_WAIT_FOREVER);
}

static xiaotai_err_t read_pointer(void *ctx, xiaotai_ui_pointer_sample_t *point)
{
    (void)ctx;
    if (panel.cursor >= panel.count) return XIAOTAI_ERR_INVALID_STATE;
    const unsigned i = panel.cursor++;
    const xiaotai_live_input_t *in = &panel.samples[i];
    *point = (xiaotai_ui_pointer_sample_t){.pressed = in->down, .x = in->x, .y = in->y};
    return panel.errors[i];
}

static xiaotai_err_t init(void)
{
    xiaotai_err_t err = panel_choices_init();
    if (!err) err = xiaotai_engine_ui_init();
    if (!err) err = xiaotai_engine_theme_lcd480_init();
    if (!err) err = panel.pages.init();
    uint32_t timer;
    if (!err) err = xiaotai_timer_start(XIAOTAI_UI_VIDEO_POLL_MS, on_owner, NULL, &timer);
    panel.scheduled = !err;
    return err;
}

xiaotai_err_t terminal_prepare(xiaotai_application_t *app, const xiaotai_ui_surface_t *d,
                               const xiaotai_live_display_t *input, bool video)
{
#if COMPANION_VIDEO
    xiaotai_ui_surface_rect_t area;
    xiaotai_err_t err = xiaotai_theme_lcd480_video_area(d, &area);
    if (err) return err;
#else
    (void)video;
    xiaotai_err_t err;
#endif
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    /* Uninstall may precede framework shutdown. Only the next inactive
     * preparation can safely discard the previous application's state. */
    xiaotai_companion_ui_reset();
    panel.touch = (d->flags & XIAOTAI_UI_SURFACE_HAS_TOUCH) != 0;
    panel.keyed = (input->declared_keys & ~XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) != 0;
    panel.input = *input;
    err = xiaotai_companion_ui_configure(&(xiaotai_companion_ui_config_t){
        .full_ui_capable = true, .has_touch = panel.touch, .declared_keys = input->declared_keys});
    if (!err) err = xiaotai_companion_ui_app(&panel.pages);
    if (!err) err = xiaotai_signal_init(&panel.request);
    if (err) return err;
    err = xiaotai_signal_init(&panel.done);
    if (err) {
        xiaotai_signal_deinit(&panel.request);
        return err;
    }
    const xiaotai_ui_pointer_ops_t pointer = {.read = read_pointer};
    err = xiaotai_ui_configure(&(xiaotai_ui_config_t){.layer_bytes = 8192});
    if (!err) err = xiaotai_ui_external_register(d, panel.touch ? &pointer : NULL);
    if (err) {
        xiaotai_signal_deinit(&panel.done);
        xiaotai_signal_deinit(&panel.request);
        return err;
    }
#if COMPANION_VIDEO
    if (video) {
        const uint32_t stride = 4U * area.width;
        panel.frame.buffer = (xiaotai_ui_surface_buffer_t){
            .pixels = xt_surface_pixels(area.height, stride), .stride_bytes = stride,
            .size_bytes = stride * area.height, .width = area.width, .height = area.height,
            .pixel_format = d->pixel_format};
        if (!panel.frame.buffer.pixels) {
            terminal_stop();
            return XIAOTAI_ERR_NO_MEM;
        }
    }
#endif
    app->init = init;
    app->foreground = panel.pages.foreground;
    return XIAOTAI_OK;
}

xiaotai_err_t terminal_start(void)
{
    /* Outside the framework owner, start opens the display synchronously.
     * No sampler or display worker is started for this foreground driver. */
    xiaotai_engine_ui_start();
    xiaotai_ui_info_t info;
    if (xiaotai_ui_inspect(0, &info) || !info.ready || strcmp(info.theme, XIAOTAI_THEME_LCD480_NAME))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    return XIAOTAI_OK;
}

#if COMPANION_VIDEO
static bool pending(void *ctx)
{
    terminal_video_t *frame = ctx;
    const bool was_visible = frame->visible;
    if (panel_video(&panel.snapshot, frame)) return false;
    return frame->visible || was_visible;
}

static bool copy_region(const xiaotai_ui_surface_buffer_t *b, const xiaotai_ui_draw_target_t *t,
                       uint16_t x, uint16_t y, uint16_t width, uint16_t height)
{
    if (!b || !t || !b->pixels || !t->pixels || !width || !height || !t->width || !t->height ||
        b->reserved[0] || b->reserved[1] || b->reserved[2] ||
        b->width != width || b->height != height || b->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 ||
        t->pixel != b->pixel_format || t->swap_bytes || (uintptr_t)t->pixels % 4 || (uintptr_t)b->pixels % 4 ||
        t->stride % 4 || t->stride < 4U * t->width ||
        (uint64_t)(t->height - 1U) * t->stride + 4U * t->width > SIZE_MAX) return false;
    const uint32_t stride = b->stride_bytes ? b->stride_bytes : width * 4U;
    if (stride % 4 || stride < width * 4U || (uint64_t)stride * height > b->size_bytes) return false;
    const unsigned left = x > t->x ? x : t->x, top = y > t->y ? y : t->y;
    unsigned right = x + width, bottom = y + height;
    if (right > t->x + (unsigned)t->width) right = t->x + t->width;
    if (bottom > t->y + (unsigned)t->height) bottom = t->y + t->height;
    if (left >= right || top >= bottom) return false;
    for (unsigned j = top; j < bottom; ++j) {
        uint8_t *dst = t->pixels + (size_t)(j - t->y) * t->stride + 4U * (left - t->x);
        const uint8_t *src = (const uint8_t *)b->pixels + (size_t)(j - y) * stride + 4U * (left - x);
        memcpy(dst, src, 4U * (right - left));
    }
    return true;
}

static bool paint(void *ctx, const xiaotai_ui_draw_target_t *target,
                  uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    const terminal_video_t *frame = ctx;
    return frame->visible && copy_region(&frame->buffer, target, x, y, w, h);
}

static void unbind(void)
{
    if (panel.installed) xiaotai_ui_video_clear(0, panel.epoch);
    panel.installed = panel.frame.visible = false;
    panel.frame.sequence = panel.frame.generation = 0;
}

static void bind_picture(const xiaotai_ui_snapshot_t *s)
{
    const bool stream = XIAOTAI_FEATURE_LIVE_VIEW && s->call.state == XIAOTAI_UI_CALL_IDLE && s->view_video &&
                        s->view.state == XIAOTAI_UI_SESSION_ACTIVE;
    const bool call = s->call.state == XIAOTAI_UI_CALL_TALKING && !s->call.ringing &&
                      companion_downlink(s) && s->call_video_rotation <= 3;
    const uint64_t business = stream ? s->view.generation : s->call.generation;
    if (!business || (!stream && !call) || s->binding.state != XIAOTAI_UI_BOUND ||
        s->provisioning != XIAOTAI_UI_SETUP_OFF) {
        unbind();
        return;
    }
    if (panel.installed && panel.frame.generation == business && panel.frame.viewing == stream &&
        (stream || panel.snapshot.call_video_rotation == s->call_video_rotation)) return;
    unbind();
    if (!++panel.epoch) ++panel.epoch;
    const xiaotai_ui_video_source_t source = {.pending = pending, .paint = paint, .ctx = &panel.frame};
    if (!xiaotai_ui_video_set(0, &source, panel.epoch)) {
        panel.installed = true;
        panel.frame.generation = business;
        panel.frame.viewing = stream;
    }
}
#endif

static void project(void)
{
    bool polled = false;
    for (unsigned i = 0; i < panel.count; ++i) {
        const uint32_t keys = panel.errors[i] ? 0 : panel.samples[i].keys & ~XIAOTAI_LIVE_INPUT_MORE;
        if (!panel.keyed && !keys) continue;
        polled = true;
        size_t actions;
        (void)xiaotai_companion_ui_poll_keys(keys, (uint32_t)ui_platform_millis(), &actions);
    }
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(s)};
    xiaotai_companion_ui_info_t info;
    bool valid = !companion_snapshot(&s) && s.revision;
    if (valid && panel.snapshot.revision != s.revision) valid = !xiaotai_companion_ui_sync();
    else {
        if (valid) companion_retry_contacts();
        if (!polled) companion_retry_listen();
    }
    if (valid) valid = !xiaotai_companion_ui_inspect(&info) && info.last_snapshot_rev == s.revision;
    if (!valid) {
#if COMPANION_VIDEO
        unbind();
#endif
        panel.snapshot.revision = 0;
    } else {
#if COMPANION_VIDEO
        if (panel.frame.buffer.pixels) bind_picture(&s);
#endif
        panel.snapshot = s;
    }
}

unsigned terminal_tick(void)
{
    panel.cursor = panel.count = 0;
    while (panel.input.poll && panel.count < INPUT_BUDGET) {
        const unsigned i = panel.count++;
        panel.samples[i] = (xiaotai_live_input_t){0};
        panel.errors[i] = panel.input.poll(&panel.samples[i]);
        const xiaotai_live_input_t *point = &panel.samples[i];
        if (panel.errors[i]) break;
        if (point->keys & XIAOTAI_LIVE_INPUT_MORE) continue;
        /* A queue probe with no new event repeats the held point. Sending it
         * twice in the same tick resets gesture distance in the renderer. */
        if (i && !panel.keyed && !point->keys && point->down && panel.samples[i - 1].down &&
            point->x == panel.samples[i - 1].x && point->y == panel.samples[i - 1].y) --panel.count;
        break;
    }
    if (!synchronize(false)) return 5;
    return xiaotai_ui_external_step(panel.touch ? panel.count : 0) ? 5 : 1;
}

bool terminal_stop(void)
{
    (void)synchronize(true);
    panel.scheduled = false;
    if (xiaotai_ui_external_close()) return false;
    xiaotai_signal_deinit(&panel.request);
    xiaotai_signal_deinit(&panel.done);
#if COMPANION_VIDEO
    xt_surface_free(panel.frame.buffer.pixels);
#endif
    memset(&panel, 0, sizeof(panel));
    return true;
}
