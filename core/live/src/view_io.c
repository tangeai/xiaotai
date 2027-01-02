// SPDX-License-Identifier: MIT
/* live_view and H5 stream-14 downlink talkback domain for core/desk live session. */
#include "live_session_internal.h"

#include "xiaotai/port/log.h"

#if CORE_PASSIVE_LISTEN
xiaotai_err_t live_view_subscription(const xiaotai_live_cloud_ops_t *ops, xiaotai_cloud_service_session *cs,
                                     uint64_t rtc, bool on)
{
    const int64_t start = xiaotai_time_us();
    const xiaotai_err_t err = ops->rtc_subscribe_audio
        ? ops->rtc_subscribe_audio(cs, rtc, LIVE_AUDIO_STREAM_VIEW_DOWN, on) : XIAOTAI_ERR_NOT_SUPPORTED;
    const int64_t done = xiaotai_time_us();
    XIAOTAI_LOGI(LIVE_TAG, "view rtc_gen=%llu op=%s stream=%u err=%d t_start=%lld t_done=%lld elapsed_us=%lld",
                 (unsigned long long)rtc, on ? "subscribe" : "unsubscribe", LIVE_AUDIO_STREAM_VIEW_DOWN,
                 (int)err, (long long)start, (long long)done, (long long)(done - start));
    return err;
}
#endif

#if XIAOTAI_FEATURE_LIVE_VIEW
static void view_io_done_job(void *ctx)
{
    (void)ctx;
    if (!live_sess_enter_operation()) return;
    live_sess_flush_pending_view_io_owner();
    live_sess_leave_operation();
}

static void post_view_io_done(uint64_t rtc_gen)
{
    if (!xiaotai_framework_active()) return;
    /* Fast-path delivery to owner. If the owner queue is transiently saturated,
     * the persistent view_*_done_pending slot and the owner-armed watchdog timer
     * (drain_timer_id) guarantee delivery without pinning ai_io_worker. */
    if (xiaotai_run(view_io_done_job, NULL) != XIAOTAI_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "view io deferred to watchdog: rtc_gen=%llu", (unsigned long long)rtc_gen);
    }
}

void live_sess_view_exec_io_op(live_ai_io_op_t *op)
{
    if (!op) return;
    if (op->kind == LIVE_VIEW_SUBSCRIBE) {
        live_lock_acquire();
        const bool valid = !g_live.ai.io_stopping &&
                           g_live.view.close == VIEW_OPEN &&
                           g_live.view.io == VIEW_SUBSCRIBE &&
                           g_live.fg_rtc_gen == op->rtc_gen &&
                           live_snap_locked()->view.state == XIAOTAI_UI_SESSION_CONNECTING;
        if (!valid) {
            bool notify = false;
            if (g_live.fg_rtc_gen == op->rtc_gen && g_live.view.io == VIEW_SUBSCRIBE) {
                g_live.view.io = VIEW_IO_IDLE;
                if (g_live.view.close != VIEW_OPEN && !g_live.ai.io_stopping) {
                    g_live.view.unsub_done_rtc_gen = op->rtc_gen;
                    notify = true;
                }
            }
            live_lock_release();
            if (notify) post_view_io_done(op->rtc_gen);
            return;
        }
        live_lock_release();

        const xiaotai_err_t serr = live_view_subscription(&op->cops, op->cs, op->rtc_gen, true);

        live_lock_acquire();
        const bool need_unsub_now = (serr == XIAOTAI_OK) &&
                                    (g_live.view.close != VIEW_OPEN || g_live.ai.io_stopping ||
                                     g_live.fg_rtc_gen != op->rtc_gen ||
                                     live_snap_locked()->view.state != XIAOTAI_UI_SESSION_CONNECTING);
        live_lock_release();

        if (need_unsub_now && op->cops.rtc_subscribe_audio) {
            (void)live_view_subscription(&op->cops, op->cs, op->rtc_gen, false);
        }

        live_lock_acquire();
        const bool match = g_live.fg_rtc_gen == op->rtc_gen;
        if (match) {
            g_live.view.io = VIEW_IO_IDLE;
            g_live.view.sub_done_rtc_gen = op->rtc_gen;
            g_live.view.sub_done_err = serr;
            g_live.view.result = need_unsub_now ? VIEW_REVERTED : VIEW_RESULT;
        }
        const bool should_post = match && !g_live.ai.io_stopping;
        live_lock_release();

        if (should_post) post_view_io_done(op->rtc_gen);
        return;
    }

    if (op->kind == LIVE_VIEW_UNSUBSCRIBE) {
        if (op->cops.rtc_subscribe_audio && op->cs && op->rtc_gen != 0U) {
            (void)live_view_subscription(&op->cops, op->cs, op->rtc_gen, false);
        }
        live_lock_acquire();
        const bool match = g_live.fg_rtc_gen == op->rtc_gen;
        if (match) {
            g_live.view.io = VIEW_IO_IDLE;
            g_live.view.audio = VIEW_PLAYBACK;
            g_live.view.unsub_done_rtc_gen = op->rtc_gen;
        }
        const bool should_post = match && !g_live.ai.io_stopping;
        live_lock_release();

        if (should_post) post_view_io_done(op->rtc_gen);
    }
}
#endif
