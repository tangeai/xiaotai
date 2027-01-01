// SPDX-License-Identifier: MIT
#include "live_screen_internal.h"
#include "xiaotai/key_gesture.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define LIVE_UI_TAG "live_ui"

/* Keep stale sessions out of both the compact projection and the gesture classifier. */
void panel_live_filter(xiaotai_ui_snapshot_t *snap)
{
#if !XIAOTAI_FEATURE_CALL || !XIAOTAI_FEATURE_WECHAT || !XIAOTAI_FEATURE_VIDEO_CALL
    const bool video = snap->call.video || snap->call.video_dir || snap->call_video_dir;
    if ((snap->call_is_wechat && !XIAOTAI_FEATURE_WECHAT) ||
        (video ? !XIAOTAI_FEATURE_VIDEO_CALL : !snap->call_is_wechat && !XIAOTAI_FEATURE_CALL))
        snap->call = (xiaotai_ui_call_t){0};
#endif
#if !XIAOTAI_FEATURE_ROOM
    snap->room = (xiaotai_ui_session_t){0};
    snap->ptt = 0;
#endif
#if !XIAOTAI_FEATURE_AI_TALK
    snap->ai = (xiaotai_ui_session_t){0};
#endif
#if !XIAOTAI_FEATURE_LIVE_VIEW
    snap->view = (xiaotai_ui_session_t){0};
#endif
    (void)snap;
}

xiaotai_err_t panel_live_snapshot(xiaotai_ui_snapshot_t *snap)
{
    const xiaotai_err_t err = xiaotai_ui_snapshot(snap);
    if (!err) panel_live_filter(snap);
    return err;
}

/* Guard the ending key until the old status disappears and a double-click
 * window elapses. A new call can still be answered immediately. */
#define ENDED_PAGE_WAIT_MS 2000U
static struct {
    uint64_t generation;             /* what the user ended; 0: nothing to watch */
    bool ai;                         /* a talk with 小钛, not a call */
    bool gone;
    uint32_t key;
    uint32_t over_ms, gone_ms;
} s_ui_ended;

#if PANEL_PHONE || XIAOTAI_FEATURE_AI_TALK
xiaotai_err_t panel_live_end_by_user(uint8_t action, uint64_t generation, uint32_t key)
{
    const xiaotai_err_t err = panel_live_post_action(action, generation, 0U, 0U);
    if (err == XIAOTAI_OK) {
        memset(&s_ui_ended, 0, sizeof s_ui_ended);
        s_ui_ended.generation = generation;
        s_ui_ended.ai = action == XIAOTAI_UI_AI_STOP;
        s_ui_ended.key = key;
        s_ui_ended.over_ms = panel_live_monotonic_now_ms();
    }
    return err;
}
#endif

/* A dropped press starts the window again, for a user who keeps pressing. */
static bool drop_second_press(const xiaotai_ui_snapshot_t *snap)
{
    if (s_ui_ended.generation == 0U || snap->call.state != XIAOTAI_UI_CALL_IDLE ||
        (s_ui_ended.ai && snap->ai.state != XIAOTAI_UI_SESSION_IDLE)) {
        return false;
    }
    s_ui_ended.gone = false;
    return true;
}

/* The key edges that count. In a room the key is the microphone and keeps working. */
uint32_t panel_live_drop_second_key(const xiaotai_ui_snapshot_t *snap, uint32_t keys)
{
    const uint32_t second = keys & s_ui_ended.key;
    if (second == 0U || snap->room.state != XIAOTAI_UI_SESSION_IDLE || !drop_second_press(snap)) return keys;
    return keys & ~second;
}

void panel_live_reset_ended(void)
{
    memset(&s_ui_ended, 0, sizeof s_ui_ended);
}

static bool ended_page_shown(const xiaotai_live_screen_t *screen)
{
    if (!screen || !screen->drawn) return false;
    return s_ui_ended.ai ? screen->shown.ai_visible : screen->shown.call_visible;
}

/* Runs on every input poll. The window counts from the poll that finds the old page gone, not from the request: the
 * platform and the panel may be slow. A panel that stays busy does not hold the key back for longer than the wait. */
static void watch_ended(const xiaotai_live_screen_t *screen)
{
    if (s_ui_ended.generation == 0U) return;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    if (panel_live_snapshot(&snap) != XIAOTAI_OK) return;
    const uint32_t now_ms = panel_live_monotonic_now_ms();
    const bool live = s_ui_ended.ai ? snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
                                          snap.ai.generation == s_ui_ended.generation
                                    : snap.call.state != XIAOTAI_UI_CALL_IDLE &&
                                          snap.call.generation == s_ui_ended.generation;
    if (live) s_ui_ended.over_ms = now_ms;
    if (live || (ended_page_shown(screen) && (uint32_t)(now_ms - s_ui_ended.over_ms) < ENDED_PAGE_WAIT_MS)) {
        s_ui_ended.gone = false;
    } else if (!s_ui_ended.gone) {
        s_ui_ended.gone = true;
        s_ui_ended.gone_ms = now_ms;
    } else if ((uint32_t)(now_ms - s_ui_ended.gone_ms) >= XIAOTAI_KEY_DOUBLE_WINDOW_MS) {
        s_ui_ended.generation = 0U;
    }
}

/* ------------------------------------------- ui_live.h L1 wiring */

enum {
    LIVE_UI_INSTALL_EMPTY = 0U,
    LIVE_UI_INSTALL_BUSY = 1U,
    LIVE_UI_INSTALL_DONE = 2U
};

#define LIVE_UI_STEP_PERIOD_MS 20U
#define LIVE_UI_KEY_CAPS_KEYS                                                                              \
    (XIAOTAI_LIVE_KEY_CAP_MAIN | XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN |             \
     XIAOTAI_LIVE_KEY_CAP_PTT | XIAOTAI_LIVE_KEY_CAP_CALL | XIAOTAI_LIVE_KEY_CAP_AUX1 |                    \
     XIAOTAI_LIVE_KEY_CAP_AUX2)
#define LIVE_UI_KEY_CAPS_ALL (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | LIVE_UI_KEY_CAPS_KEYS)

static atomic_uint s_ui_install_state;
static xiaotai_live_display_t s_ui_display;
static atomic_uint s_ui_video_state;
static xiaotai_live_video_source_t s_ui_video_source;
static uint16_t *s_ui_app_strip;
static bool s_ui_app_bound;
static uint32_t s_ui_app_timer;
static uint32_t s_ui_poll_err_count;
static xiaotai_err_t s_ui_poll_last_err;
static uint32_t s_ui_draw_err_count;
static xiaotai_err_t s_ui_draw_last_err;
static uint32_t s_ui_step_err_count;
static xiaotai_err_t s_ui_step_last_err;

#define LIVE_UI_LOG_REPEAT_STRIDE 256U

static bool should_log_repeated_error(uint32_t count, xiaotai_err_t err, xiaotai_err_t prev_err)
{
    return count == 1U || err != prev_err || (count % LIVE_UI_LOG_REPEAT_STRIDE) == 0U;
}

static void release_ui_app_resources(void)
{
    if (s_ui_app_timer != 0U) {
        if (xiaotai_framework_active()) xiaotai_timer_cancel(s_ui_app_timer);
        s_ui_app_timer = 0U;
    }
    s_ui_app_bound = false;
    panel_live_wipe_bytes(panel_live_app_screen(), sizeof(xiaotai_live_screen_t));
    if (s_ui_app_strip) {
        xiaotai_mem_free(s_ui_app_strip);
        s_ui_app_strip = NULL;
    }
}

static void reset_ui_input_state(void)
{
    s_ui_poll_err_count = 0U;
    s_ui_poll_last_err = XIAOTAI_OK;
    s_ui_draw_err_count = 0U;
    s_ui_draw_last_err = XIAOTAI_OK;
    s_ui_step_err_count = 0U;
    s_ui_step_last_err = XIAOTAI_OK;
    panel_live_reset_keys(s_ui_display.declared_keys);
    release_ui_app_resources();
}

static xiaotai_err_t installed_present_adapter(const xiaotai_live_screen_area_t *area, const uint16_t *pixels,
                                               void *ctx)
{
    (void)ctx;
    if (!area || !pixels) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_load_explicit(&s_ui_install_state, memory_order_acquire) != LIVE_UI_INSTALL_DONE ||
        !s_ui_display.present) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    return s_ui_display.present(area->x, area->y, area->width, area->height, pixels);
}

xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display)
{
    if (!display) return XIAOTAI_ERR_INVALID_ARG;
    if ((display->declared_keys & ~LIVE_UI_KEY_CAPS_ALL) != 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (display->declared_keys != 0U && (display->declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) == 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (display->poll == NULL && (display->declared_keys & LIVE_UI_KEY_CAPS_KEYS) != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (display->present != NULL) {
        if (display->width == 0U || display->height == 0U || display->strip_rows == 0U ||
            display->strip_rows > display->height) {
            return XIAOTAI_ERR_INVALID_ARG;
        }
    } else {
        /* Headless (with or without poll) MUST have all display geometry fields zeroed. */
        if (display->width != 0U || display->height != 0U || display->strip_rows != 0U || display->swap_bytes) {
            return XIAOTAI_ERR_INVALID_ARG;
        }
    }
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;

    unsigned expected = LIVE_UI_INSTALL_EMPTY;
    if (!atomic_compare_exchange_strong_explicit(&s_ui_install_state, &expected, LIVE_UI_INSTALL_BUSY,
                                                 memory_order_acq_rel, memory_order_acquire)) {
        return XIAOTAI_ERR_INVALID_STATE;
    }

    s_ui_display = *display;
    reset_ui_input_state();
    if (xiaotai_framework_active()) {
        panel_live_wipe_bytes(&s_ui_display, sizeof s_ui_display);
        atomic_store_explicit(&s_ui_install_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    atomic_store_explicit(&s_ui_install_state, LIVE_UI_INSTALL_DONE, memory_order_release);
    return XIAOTAI_OK;
}

void xiaotai_live_ui_reset(void)
{
    (void)atomic_exchange_explicit(&s_ui_install_state, LIVE_UI_INSTALL_BUSY, memory_order_acq_rel);
    panel_live_wipe_bytes(&s_ui_display, sizeof s_ui_display);
    (void)atomic_exchange_explicit(&s_ui_video_state, LIVE_UI_INSTALL_BUSY, memory_order_acq_rel);
    panel_live_wipe_bytes(&s_ui_video_source, sizeof s_ui_video_source);
    atomic_store_explicit(&s_ui_video_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
    reset_ui_input_state();
    atomic_store_explicit(&s_ui_install_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
}

bool xiaotai_live_ui_installed(xiaotai_live_display_t *out)
{
    if (atomic_load_explicit(&s_ui_install_state, memory_order_acquire) != LIVE_UI_INSTALL_DONE) {
        return false;
    }
    if (out) *out = s_ui_display;
    return true;
}

xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *source)
{
    const bool clear = (source == NULL) || (source->acquire == NULL && source->release == NULL);
    if (!clear && (source->acquire == NULL || source->release == NULL)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;

    unsigned prev = atomic_load_explicit(&s_ui_video_state, memory_order_acquire);
    for (;;) {
        if (prev == LIVE_UI_INSTALL_BUSY) return XIAOTAI_ERR_INVALID_STATE;
        if (atomic_compare_exchange_weak_explicit(&s_ui_video_state, &prev, LIVE_UI_INSTALL_BUSY,
                                                  memory_order_acq_rel, memory_order_acquire)) {
            break;
        }
    }

    if (xiaotai_framework_active()) {
        atomic_store_explicit(&s_ui_video_state, prev, memory_order_release);
        return XIAOTAI_ERR_INVALID_STATE;
    }

    if (clear) {
        panel_live_wipe_bytes(&s_ui_video_source, sizeof s_ui_video_source);
        atomic_store_explicit(&s_ui_video_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
    } else {
        s_ui_video_source = *source;
        atomic_store_explicit(&s_ui_video_state, LIVE_UI_INSTALL_DONE, memory_order_release);
    }
    return XIAOTAI_OK;
}

bool xiaotai_live_video_ui_installed(xiaotai_live_video_source_t *out)
{
    if (atomic_load_explicit(&s_ui_video_state, memory_order_acquire) != LIVE_UI_INSTALL_DONE) {
        return false;
    }
    if (out) *out = s_ui_video_source;
    return true;
}

xiaotai_err_t xiaotai_live_ui_bind_screen(xiaotai_live_screen_t *screen, uint16_t *strip)
{
    if (!screen || !strip) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;
    if (!disp.present) return XIAOTAI_ERR_NOT_SUPPORTED;

    const xiaotai_live_screen_config_t cfg = {
        .width = disp.width,
        .height = disp.height,
        .strip = strip,
        .strip_rows = disp.strip_rows,
        .swap_bytes = disp.swap_bytes,
        .present = installed_present_adapter,
        .ctx = NULL,
    };
    return xiaotai_live_screen_init(screen, &cfg);
}

xiaotai_err_t xiaotai_live_ui_poll_input(xiaotai_live_screen_t *screen, xiaotai_live_input_t *out_sample, bool *acted)
{
    if (acted) *acted = false;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;
    if (!disp.poll) return XIAOTAI_OK;
    watch_ended(screen);

    xiaotai_live_input_t sample = {0};
    const xiaotai_err_t err = disp.poll(&sample);
    if (err != XIAOTAI_OK) {
        /* A panel that keeps failing must not stop the keys: without a new edge this retries a release that found
         * the UI busy and lets held keys and clicks reach their time. The caller still gets the poll error. */
        (void)panel_live_key_edges(screen, s_ui_display.declared_keys, 0U, acted);
        return err;
    }
#if XIAOTAI_FEATURE_AI_TALK
    const bool main = !disp.declared_keys || (disp.declared_keys & XIAOTAI_LIVE_KEY_CAP_MAIN);
    if (screen && (sample.down || (main && (sample.keys & XIAOTAI_LIVE_KEY_PRESSED))))
        ui_notice_dismiss(&screen->ai_notice);
#endif
    if (out_sample) *out_sample = sample;
    return panel_live_key_edges(screen, s_ui_display.declared_keys, sample.keys, acted);
}

xiaotai_err_t xiaotai_live_ui_step(xiaotai_live_screen_t *screen, bool *painted, bool *acted)
{
    if (painted) *painted = false;
    if (acted) *acted = false;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;

    xiaotai_err_t perr = XIAOTAI_OK;
    if (disp.poll != NULL) {
        perr = xiaotai_live_ui_poll_input(screen, NULL, acted);
        if (perr != XIAOTAI_OK) {
            const xiaotai_err_t prev = s_ui_poll_last_err;
            ++s_ui_poll_err_count;
            s_ui_poll_last_err = perr;
            if (should_log_repeated_error(s_ui_poll_err_count, perr, prev)) {
                XIAOTAI_LOGW(LIVE_UI_TAG, "input poll failed: err=%d count=%" PRIu32, (int)perr, s_ui_poll_err_count);
            }
        } else if (s_ui_poll_err_count > 0U) {
            XIAOTAI_LOGI(LIVE_UI_TAG, "input poll recovered after %" PRIu32 " errors", s_ui_poll_err_count);
            s_ui_poll_err_count = 0U;
            s_ui_poll_last_err = XIAOTAI_OK;
        }
    }

#if XIAOTAI_FEATURE_ROOM
    if (disp.poll == NULL) panel_live_retry_release(acted);
#endif

    if (disp.present != NULL && screen != NULL) {
        const bool first_pending = (screen->draws == 0U);
        bool local_painted = false;
        const xiaotai_err_t derr = xiaotai_live_screen_draw(screen, &local_painted);
        if (painted) *painted = local_painted;
        if (derr != XIAOTAI_OK) {
            const xiaotai_err_t prev = s_ui_draw_last_err;
            ++s_ui_draw_err_count;
            s_ui_draw_last_err = derr;
            if (should_log_repeated_error(s_ui_draw_err_count, derr, prev)) {
                if (derr == XIAOTAI_ERR_BUSY) {
                    XIAOTAI_LOGW(LIVE_UI_TAG, "display present busy: retry next tick (y=%u count=%" PRIu32 ")",
                                 (unsigned)screen->resume_y, s_ui_draw_err_count);
                } else {
                    XIAOTAI_LOGE(LIVE_UI_TAG, "display present failed: err=%d count=%" PRIu32,
                                 (int)derr, s_ui_draw_err_count);
                }
            }
            return derr;
        }
        if (s_ui_draw_err_count > 0U) {
            XIAOTAI_LOGI(LIVE_UI_TAG, "display present recovered after %" PRIu32 " errors", s_ui_draw_err_count);
            s_ui_draw_err_count = 0U;
            s_ui_draw_last_err = XIAOTAI_OK;
        }
        if (first_pending && local_painted && screen->drawn) {
            XIAOTAI_LOGI(LIVE_UI_TAG, "first frame painted (%ux%u strip_rows=%u swap=%u)",
                         (unsigned)screen->config.width, (unsigned)screen->config.height,
                         (unsigned)screen->config.strip_rows, (unsigned)screen->config.swap_bytes);
        }
        return XIAOTAI_OK;
    }

    return perr;
}

static void live_ui_app_tick(void *ctx);

static void live_ui_app_run_step(void)
{
    const xiaotai_err_t serr = xiaotai_live_ui_step(s_ui_app_bound ? panel_live_app_screen() : NULL, NULL, NULL);
    if (serr == XIAOTAI_ERR_INVALID_STATE) {
        const xiaotai_err_t prev = s_ui_step_last_err;
        ++s_ui_step_err_count;
        s_ui_step_last_err = serr;
        if (should_log_repeated_error(s_ui_step_err_count, serr, prev)) {
            XIAOTAI_LOGW(LIVE_UI_TAG, "ui step invalid state: err=%d count=%" PRIu32,
                         (int)serr, s_ui_step_err_count);
        }
    } else if (serr == XIAOTAI_OK && s_ui_step_err_count > 0U) {
        s_ui_step_err_count = 0U;
        s_ui_step_last_err = XIAOTAI_OK;
    }
    const xiaotai_err_t terr = xiaotai_timer_start(LIVE_UI_STEP_PERIOD_MS, live_ui_app_tick, NULL, &s_ui_app_timer);
    if (terr != XIAOTAI_OK) {
        XIAOTAI_LOGE(LIVE_UI_TAG, "ui timer start failed: err=%d", (int)terr);
    }
}

static void live_ui_app_tick(void *ctx)
{
    (void)ctx;
    s_ui_app_timer = 0U;
    if (!xiaotai_framework_active()) return;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return;
    if (!s_ui_app_bound && !disp.poll) return;

    live_ui_app_run_step();
}

static xiaotai_err_t live_ui_app_init(void)
{
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;

    release_ui_app_resources();
    if (disp.present != NULL) {
        /* Unsupported displays keep their shared binding and input, without
         * allocating a colour strip or scheduling a display-only timer. */
        const xiaotai_err_t geometry = panel_live_check_geometry(disp.width, disp.height, false);
        if (geometry == XIAOTAI_ERR_NOT_SUPPORTED) return XIAOTAI_OK;
        if (geometry != XIAOTAI_OK) return geometry;
        const size_t pixels = (size_t)disp.width * (size_t)disp.strip_rows;
        s_ui_app_strip = (uint16_t *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, pixels, sizeof(uint16_t));
        if (!s_ui_app_strip) return XIAOTAI_ERR_NO_MEM;
        const xiaotai_err_t err = xiaotai_live_ui_bind_screen(panel_live_app_screen(), s_ui_app_strip);
        if (err != XIAOTAI_OK) {
            release_ui_app_resources();
            return err;
        }
        s_ui_app_bound = true;
    }
    return XIAOTAI_OK;
}

static void live_ui_app_start(void)
{
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return;
    if (!s_ui_app_bound && !disp.poll) return;

    live_ui_app_run_step();
}

static void live_ui_app_foreground(bool foreground)
{
    panel_live_foreground(foreground, s_ui_app_bound ? panel_live_app_screen() : NULL);
    if (foreground && s_ui_app_bound) xiaotai_live_screen_invalidate(panel_live_app_screen());
}

xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;

    const xiaotai_application_t app = {
        .name = "live_ui",
        .init = live_ui_app_init,
        .start = live_ui_app_start,
        .foreground = live_ui_app_foreground,
    };
    *out = app;
    return XIAOTAI_OK;
}
