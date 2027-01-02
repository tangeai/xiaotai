// SPDX-License-Identifier: MIT
#include <string.h>
#include "companion_ui_internal.h"
#include "companion_video.h"
#include "../../ui_themes/ai_start_notice.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_live.h"

/* One owner polls the combined input. Only the renderer consumes pointer
 * samples and paints. Video clear fences the renderer before reuse. */
enum { SAMPLES = 8, POLL_MS = 20 };
static struct {
    xiaotai_live_display_t display;
#if COMPANION_VIDEO
    companion_video_t video;
    uint64_t requested_session, attempt_revision;
    int64_t retry_at_us;
    unsigned attempts;
#endif
    bool foreground, touch, ignore_contact, missed_poll;
    uint8_t display_index;
    uint64_t session, revision;
    uint32_t epoch;
    xiaotai_ui_pointer_sample_t samples[SAMPLES], last_sent, current;
} live;
static atomic_uint head, tail;
static atomic_bool cancel_touch;
#if COMPANION_VIDEO
static atomic_uint s_flush_strips, s_flush_us_sum;
#endif

companion_binding_t companion_binding;

bool companion_live_installed(void)
{
    return live.display.present != NULL;
}

xiaotai_err_t xiaotai_live_ui_companion_video_presenter_install(
    xiaotai_live_video_present_fn_t present_video_rect, void *ctx)
{
    if (!present_video_rect && ctx) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_framework_active() || companion_binding == COMPANION_UNBOUND || !companion_live_installed())
        return XIAOTAI_ERR_INVALID_STATE;
    /* The UI registry rejects initialized engines before touching the slot. */
    return xiaotai_ui_video_presenter_register(live.display_index, present_video_rect, ctx);
}

#if COMPANION_VIDEO
/* Standalone previews can supply their own video source. Live pages only
 * reserve the video background after the renderer accepts a session. */
bool companion_video_available(void)
{
    return !companion_live_installed() || live.session != 0;
}
#endif

static xiaotai_err_t pointer_read(void *ctx, xiaotai_ui_pointer_sample_t *out)
{
    (void)ctx;
    /* Only the consumer advances tail. The owner stops publishing until
     * the cancelled contact and all its buffered moves have been dropped. */
    if (atomic_load(&cancel_touch)) {
        atomic_store(&tail, atomic_load(&head));
        live.current.pressed = false;
        atomic_store(&cancel_touch, false);
        return XIAOTAI_ERR_BUSY;
    }
    const unsigned at = atomic_load(&tail);
    if (at != atomic_load(&head)) {
        live.current = live.samples[at % SAMPLES];
        atomic_store(&tail, at + 1);
    }
    *out = live.current;
    return XIAOTAI_OK;
}

static int present(void *ctx, const xiaotai_ui_surface_rect_t *r, const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    const xiaotai_live_display_t *d = &live.display;
    if (!r || !src || !src->pixels || !r->width || !r->height ||
        r->x + r->width > d->width || r->y + r->height > d->height ||
        src->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565 ||
        src->width != r->width || src->height != r->height ||
        (src->stride_bytes && src->stride_bytes != 2U * r->width) ||
        src->size_bytes < 2ULL * r->width * r->height ||
        (uintptr_t)src->pixels % _Alignof(uint16_t)) return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;

    if (r->height > d->strip_rows) return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
#if COMPANION_VIDEO
    const int64_t t0 = xiaotai_time_us();
#endif
    const xiaotai_err_t err = d->present(r->x, r->y, r->width, r->height, src->pixels);
#if COMPANION_VIDEO
    const int64_t dt = xiaotai_time_us() - t0;
    if (err == XIAOTAI_OK && dt > 0) {
        atomic_fetch_add_explicit(&s_flush_strips, 1U, memory_order_relaxed);
        atomic_fetch_add_explicit(&s_flush_us_sum, (unsigned)(dt > UINT32_MAX ? UINT32_MAX : dt),
                                  memory_order_relaxed);
    }
#endif
    if (err == XIAOTAI_ERR_BUSY) return XIAOTAI_UI_SURFACE_ERR_BUSY;
    return err == XIAOTAI_OK ? XIAOTAI_UI_SURFACE_OK : XIAOTAI_UI_SURFACE_ERR_FAIL;
}

xiaotai_err_t companion_live_install(const xiaotai_live_display_t *d,
                                     const xiaotai_live_video_source_t *video, bool touch,
                                     const xiaotai_ui_surface_accel_t *accel, void *accel_ctx)
{
    if (live.display.present) return XIAOTAI_ERR_INVALID_STATE;
    if (!d || !d->present || !d->width || !d->height || !d->strip_rows || d->strip_rows > d->height ||
        (d->declared_keys && !(d->declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT)) ||
        (d->declared_keys & ~(2U * XIAOTAI_LIVE_KEY_CAP_AUX2 - 1U)) ||
        (!d->poll && (d->declared_keys & ~XIAOTAI_LIVE_KEY_CAPS_EXPLICIT)) ||
        (video && !!video->acquire != !!video->release)) return XIAOTAI_ERR_INVALID_ARG;
    if (2ULL * d->width * d->height > UINT32_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    touch = touch && d->poll && !d->no_touch;
    /* A full landscape strip must fit in one 4 KiB transfer. */
    uint16_t rows = d->strip_rows;
    if (d->width == 320 && d->height == 240 && rows > 6) rows = 6;
    const xiaotai_ui_pointer_ops_t pointer = {.read = pointer_read};
    const xiaotai_ui_surface_t surface = {
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(surface),
        .width = d->width, .height = d->height, .strip_rows = rows,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565, .mode = XIAOTAI_UI_SURFACE_PARTIAL,
        .flags = XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE |
                 (touch ? XIAOTAI_UI_SURFACE_HAS_TOUCH : 0U) |
                 (d->swap_bytes ? XIAOTAI_UI_SURFACE_SWAP_BYTES : 0U) |
                 (d->width % 2 ? 0U : XIAOTAI_UI_SURFACE_EVEN_COLS) |
                 ((d->height | rows) % 2 ? 0U : XIAOTAI_UI_SURFACE_EVEN_ROWS),
        .ops = {.present = present},
    };
#if COMPANION_VIDEO
    companion_video_t canvas = {.width = d->width, .height = d->height};
    if (d->width >= 800 && d->height >= 480 && d->width > d->height) {
        canvas.width -= 160;
        canvas.background = 0x10a3; /* #101418 in RGB565 */
    }
    if (video && video->acquire) {
        enum { VIDEO_CANVAS_ALIGN = 128U };
        const uint64_t raw_bytes = 2ULL * canvas.width * canvas.height;
        const uint64_t aligned = (raw_bytes + VIDEO_CANVAS_ALIGN - 1U) & ~(uint64_t)(VIDEO_CANVAS_ALIGN - 1U);
        if (aligned > UINT32_MAX || aligned > SIZE_MAX - VIDEO_CANVAS_ALIGN) return XIAOTAI_ERR_INVALID_SIZE;
        const size_t aligned_bytes = (size_t)aligned;
        canvas.pixels_raw = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1U, aligned_bytes + VIDEO_CANVAS_ALIGN);
        if (!canvas.pixels_raw) {
            XIAOTAI_LOGW(COMPANION_TAG, "video canvas unavailable (%zu bytes), keeping base UI",
                         aligned_bytes + VIDEO_CANVAS_ALIGN);
        } else {
            canvas.source = *video;
            const uintptr_t aligned_ptr =
                ((uintptr_t)canvas.pixels_raw + (uintptr_t)(VIDEO_CANVAS_ALIGN - 1U)) &
                ~(uintptr_t)(VIDEO_CANVAS_ALIGN - 1U);
            canvas.pixels = (uint16_t *)aligned_ptr;
            canvas.pixels_capacity = (uint32_t)aligned_bytes;
            if (accel) canvas.accel = *accel;
            canvas.accel_ctx = accel_ctx;
            canvas.flush_strips = &s_flush_strips;
            canvas.flush_us_sum = &s_flush_us_sum;
        }
    }
#else
    (void)accel;
    (void)accel_ctx;
#endif
    const xiaotai_err_t err = xiaotai_ui_surface_register(&surface, touch ? &pointer : NULL, &live.display_index);
    if (err != XIAOTAI_OK) {
#if COMPANION_VIDEO
        xiaotai_mem_free(canvas.pixels_raw);
#endif
        return err;
    }
    live.display = *d;
    live.display.strip_rows = rows;
    live.touch = touch;
#if COMPANION_VIDEO
    canvas.display = live.display_index;
    live.video = canvas;
#endif
    live.foreground = true;
    return XIAOTAI_OK;
}

#if COMPANION_VIDEO
enum { VIDEO_ATTEMPTS = 4 };

static bool retry_due(void)
{
    return live.attempts && live.attempts < VIDEO_ATTEMPTS && xiaotai_time_us() >= live.retry_at_us;
}

static void clear_video(void)
{
    live.requested_session = 0;
    live.attempts = 0;
    if (!live.session) return;
    xiaotai_ui_video_clear(live.display_index, live.epoch);
    live.session = 0;
    live.video.valid = false;
    live.video.original = (xiaotai_live_video_frame_t){0};
    live.video.borders_cleared = false;
    live.video.last_used_sw = false;
    live.video.pic_x = live.video.pic_y = live.video.pic_w = live.video.pic_h = 0U;
    live.video.sequence = 0;
    live.video.stat_window_us = 0;
    live.video.stat_frames = 0U;
    live.video.stat_direct_frames = 0U;
    live.video.stat_direct_us_sum = 0U;
    live.video.stat_hw_frames = 0U;
    live.video.stat_sw_frames = 0U;
    live.video.stat_hw_us_sum = 0ULL;
    live.video.stat_sw_us_sum = 0ULL;
}
#endif

void companion_live_sync(const xiaotai_ui_snapshot_t *s)
{
    if (!live.display.present || !live.foreground) return;
    live.revision = s->revision;
#if COMPANION_VIDEO
    if (!live.video.pixels) return;
    const bool view = XIAOTAI_FEATURE_LIVE_VIEW && s->call.state == XIAOTAI_UI_CALL_IDLE && s->view_video &&
                      s->view.state == XIAOTAI_UI_SESSION_ACTIVE;
    const bool call = s->call.state == XIAOTAI_UI_CALL_TALKING && !s->call.ringing &&
                      companion_downlink(s);
    const uint64_t session = view ? s->view.generation : s->call.generation;
    if ((!view && !call) || !session || s->binding.state != XIAOTAI_UI_BOUND ||
        s->provisioning != XIAOTAI_UI_SETUP_OFF) {
        clear_video();
        return;
    }
    const uint8_t rotation = call ? s->call_video_rotation & 3U : 0U;
    if (session == live.requested_session && call == live.video.call && rotation == live.video.rotation_steps) {
        /* Exhaustion only suppresses retries for the snapshot that failed. */
        if (!live.session && live.attempts >= VIDEO_ATTEMPTS && s->revision != live.attempt_revision) {
            live.attempts = 0;
        } else if (!retry_due()) return;
    } else {
        /* A new request cancels retries and fences the old canvas before reuse. */
        clear_video();
        live.requested_session = session;
        live.video.call = call;
        live.video.rotation_steps = rotation;
        if (!++live.epoch) ++live.epoch;
    }
    const xiaotai_ui_video_source_t source = {
        .pending = companion_video_pending,
        .paint = companion_video_paint,
        .ctx = &live.video,
        .placement = companion_video_placement,
    };
    live.attempt_revision = s->revision;
    if (xiaotai_ui_video_set(live.display_index, &source, live.epoch) == XIAOTAI_OK) {
        live.session = session;
        live.attempts = 0;
    } else {
        /* The theme may not have registered its region yet. Retry at
         * 100, 200 and 400 ms intervals, even with an unchanged snapshot. */
        live.retry_at_us = xiaotai_time_us() + (100000LL << live.attempts);
        ++live.attempts;
    }
#endif
}

#if XIAOTAI_FEATURE_AI_TALK
static const char *ai_start_text(uint8_t reason)
{
    switch (reason) {
    case XIAOTAI_UI_AI_START_ERROR_NO_MEMORY: return "内存不足，AI 启动失败";
    case XIAOTAI_UI_AI_START_ERROR_CONNECT: return "AI 连接失败，请重试";
    case XIAOTAI_UI_AI_START_ERROR_TIMEOUT: return "AI 启动超时，请重试";
    case XIAOTAI_UI_AI_START_ERROR_MEDIA: return "音频启动失败，请重试";
    case XIAOTAI_UI_AI_START_ERROR_RESOURCE: return "音视频繁忙，请稍后重试";
    case XIAOTAI_UI_AI_START_ERROR_OFFLINE: return "设备未联网，请检查网络";
    case XIAOTAI_UI_AI_START_ERROR_NONE: return "";
    case XIAOTAI_UI_AI_START_ERROR_OTHER:
    default: return "AI 启动失败，请重试";
    }
}

static void hide_ai_toast(const companion_ui_state_t *st)
{
    xiaotai_view_show(&(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_NOTICE, .layer = XIAOTAI_LAYER_TOAST, .display = st->cfg.display,
        .id = COMP_AI_NOTICE_ID, .flags = XIAOTAI_VIEW_DISMISS,
    });
}

void companion_dismiss_ai_notice(companion_ui_state_t *st)
{
    if (!st->ai_notice.reason) return;
    ui_notice_dismiss(&st->ai_notice);
    hide_ai_toast(st);
}

void companion_update_ai_notice(companion_ui_state_t *st, uint32_t now)
{
    ui_transient_notice_t *notice = &st->ai_notice;
    const bool visible = notice->reason != 0;
    bool home = st->active_page == XIAOTAI_COMPANION_PAGE_HOME && !st->overlay_id[0];
    if (home && (visible || (st->snap.ai_start_error && notice->seq != st->snap.ai_start_error_seq))) {
        xiaotai_ui_ota_snapshot_t ota;
        if (companion_ota_read(&ota) && ota.stage >= XIAOTAI_UI_OTA_PREPARING && ota.stage <= XIAOTAI_UI_OTA_TRIAL)
            home = false;
    }
    if (ai_start_notice_update(notice, &st->snap, home, now)) {
        const bool eyes = !live.touch && live.display.width == 320 && live.display.height == 160;
        const char *text = eyes ? ai_start_short_text(notice->reason) : ai_start_text(notice->reason);
        xiaotai_view_show(&(xiaotai_view_t){
            .kind = XIAOTAI_VIEW_NOTICE, .layer = XIAOTAI_LAYER_TOAST, .display = st->cfg.display,
            .id = COMP_AI_NOTICE_ID, .text = text, .duration_ms = AI_START_NOTICE_MS,
        });
    } else if (visible && !notice->reason) {
        hide_ai_toast(st);
    }
}
#endif

void companion_live_foreground(bool active)
{
    live.foreground = active;
    if (!active) {
#if COMPANION_VIDEO
        clear_video();
#endif
        if (live.touch) {
            live.ignore_contact = false;
            live.missed_poll = false;
            live.last_sent.pressed = false;
            atomic_store(&cancel_touch, true);
        }
    }
}

/* Filter at contact start, before a tap can outlive the window in the
 * renderer queue. Use the original down point with finger drift allowance. */
static bool ignore_touch(const xiaotai_live_input_t *input)
{
    if (!input->down) live.ignore_contact = false;
    if (live.ignore_contact || !input->down || live.last_sent.pressed) return live.ignore_contact;
    companion_ui_state_t *st = companion_ui_state();
    const uint32_t now = (uint32_t)(xiaotai_time_us() / 1000);
    const int dx = (int)input->x - st->ended.touch.x;
    const int dy = (int)input->y - st->ended.touch.y;
    const int radius = (live.display.width < live.display.height ? live.display.width : live.display.height) / 8;
    if (st->ended.touch.pressed && companion_guard_touch(st, now) &&
        dx >= -radius && dx <= radius && dy >= -radius && dy <= radius) {
        st->ended.gone_ms = now;
        live.ignore_contact = true;
        return true;
    }
    st->touch_origin = (xiaotai_ui_pointer_sample_t){.pressed = true, .x = input->x, .y = input->y};
    return false;
}

static void publish_touch(const xiaotai_live_input_t *input, bool failed)
{
    if (!live.touch || atomic_load(&cancel_touch)) return;
    /* Keep the last contact for one missing poll, never for a real up or overflow. */
    if (failed && live.last_sent.pressed && !live.missed_poll) {
        live.missed_poll = true;
        return;
    }
    live.missed_poll = false;
    const unsigned at = atomic_load(&head);
    if (failed || at - atomic_load(&tail) >= SAMPLES - 1) {
        live.last_sent.pressed = false;
        atomic_store(&cancel_touch, true);
        return;
    }
#if XIAOTAI_FEATURE_AI_TALK
    if (input->down && !live.last_sent.pressed) companion_dismiss_ai_notice(companion_ui_state());
#endif
    if (ignore_touch(input)) return;
    if (live.last_sent.pressed == input->down &&
        (!input->down || (live.last_sent.x == input->x && live.last_sent.y == input->y))) return;
    live.last_sent = (xiaotai_ui_pointer_sample_t){
        .pressed = input->down, .x = input->x, .y = input->y,
    };
    live.samples[at % SAMPLES] = live.last_sent;
    atomic_store(&head, at + 1);
}

static void tick(void *ctx)
{
    (void)ctx;
    if (!live.display.present || !xiaotai_framework_active()) return;
    uint32_t id;
    const xiaotai_err_t err = xiaotai_timer_start(POLL_MS, tick, NULL, &id);
    if (err != XIAOTAI_OK) XIAOTAI_LOGW(COMPANION_TAG, "input timer failed: err=%d", (int)err);
    if (!live.foreground) {
        companion_retry_listen();
        return;
    }
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(s)};
    companion_ui_state_t *ui = companion_ui_state();
    xiaotai_ui_ota_snapshot_t ota;
    const bool ota_changed = ui->active_page == XIAOTAI_COMPANION_PAGE_MENU && ui->menu == MENU_ABOUT &&
                             companion_ota_read(&ota) && ota.revision != ui->ota_revision;
    const bool valid = xiaotai_ui_snapshot(&s) == XIAOTAI_OK;
    bool changed = ota_changed || (valid && s.revision != live.revision);
#if COMPANION_VIDEO
    if (valid && retry_due()) changed = true;
#endif
    const bool synced = changed && xiaotai_companion_ui_sync() == XIAOTAI_OK;
#if XIAOTAI_FEATURE_AI_TALK
    /* OTA progress and the notice deadline are independent of the hot revision. */
    if (!synced && ui->ai_notice.reason)
        companion_update_ai_notice(ui, (uint32_t)(xiaotai_time_us() / 1000));
#endif
    if (valid && !changed) companion_retry_contacts();
    if (!live.display.poll) {
        if (!synced) companion_retry_listen();
        return;
    }
    for (unsigned i = 0; i < SAMPLES; ++i) {
        xiaotai_live_input_t input = {0};
        const bool failed = live.display.poll(&input) != XIAOTAI_OK;
        publish_touch(&input, failed);
        /* An empty edge set still advances holds and double-click deadlines. */
        if (failed) input.keys = 0;
        size_t actions;
        (void)xiaotai_companion_ui_poll_keys(input.keys & ~XIAOTAI_LIVE_INPUT_MORE,
                                             (uint32_t)(xiaotai_time_us() / 1000), &actions);
        if (!(input.keys & XIAOTAI_LIVE_INPUT_MORE)) break;
    }
}

void companion_live_start(void)
{
    if (!live.display.present) return;
    (void)xiaotai_companion_ui_sync();
    tick(NULL);
}

void xiaotai_companion_ui_uninstall(void)
{
    if (!live.display.present || xiaotai_framework_active()) return;
    xiaotai_ui_reset();
#if COMPANION_VIDEO
    xiaotai_mem_free(live.video.pixels_raw);
#endif
    memset(&live, 0, sizeof live);
    atomic_store(&cancel_touch, false);
    atomic_store(&head, 0);
    atomic_store(&tail, 0);
#if COMPANION_VIDEO
    atomic_store(&s_flush_strips, 0U);
    atomic_store(&s_flush_us_sum, 0U);
#endif
    xiaotai_companion_ui_reset();
}
