// SPDX-License-Identifier: MIT
/* live_view and H5 stream-14 downlink talkback domain for core/desk live session. */
#include "live_session_internal.h"
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "live_watch.h"
#include "local.h"
#endif

#include "xiaotai/port/log.h"

bool live_sess_has_pending_view_io_locked(void)
{
    return g_live.view_sub_done_pending || g_live.view_unsub_done_pending ||
           g_live.view_subscribing || g_live.view_unsubscribing;
}

static bool view_connecting_locked(uint64_t biz_gen, uint64_t rtc_gen)
{
    const bool media_ok = !g_live.view_media_lease.active ||
                          (g_live.view_media_lease.granted &&
                           !g_live.view_media_lease.returning && !g_live.view_media_lease.reclaimed);
    return live_snap_locked()->view.state == XIAOTAI_UI_SESSION_CONNECTING &&
           live_snap_locked()->view.generation == biz_gen && g_live.fg_rtc_gen == rtc_gen &&
           !g_live.view_closing && !g_live.view_waiting_drain &&
           g_live.fg_lease.active && g_live.fg_lease.granted &&
           !g_live.fg_lease.returning && !g_live.fg_lease.reclaimed && media_ok;
}

void live_sess_cancel_passive_view_timer_locked(void)
{
    if (g_live.view_passive_retry_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.view_passive_retry_timer_id);
        g_live.view_passive_retry_timer_id = 0U;
    }
    g_live.view_passive_retry_timer_gen = 0U;
    g_live.view_passive_backoff_online_gen = 0U;
}

static uint32_t passive_view_backoff_ms(uint32_t attempt)
{
    const unsigned shift = attempt > 5U ? 5U : (unsigned)attempt;
    const uint64_t scaled = (uint64_t)LIVE_PASSIVE_VIEW_RETRY_BASE_MS << shift;
    return (uint32_t)(scaled > LIVE_PASSIVE_VIEW_RETRY_MAX_MS ? LIVE_PASSIVE_VIEW_RETRY_MAX_MS : scaled);
}

static bool passive_view_env_eligible_locked(void)
{
    return g_live.registered && !g_live.ai_io_stopping &&
           !live_sess_system_busy_locked() &&
           xiaotai_framework_active() && !xiaotai_quiesced() && !xiaotai_restart_pending() &&
           live_snap_locked()->binding.state == XIAOTAI_UI_BOUND &&
           g_live.cloud_online && g_live.online_gen != 0U &&
           g_live.has_cloud_ops && g_live.cloud_session != NULL &&
           g_live.cloud_ops.rtc_start != NULL;
}

static void on_passive_view_retry_timeout(void *ctx)
{
    const uint32_t expected_lo = (uint32_t)(uintptr_t)ctx;
    bool matched = false;
    live_lock_acquire();
    if (g_live.view_passive_retry_timer_id != 0U &&
        (uint32_t)g_live.view_passive_retry_timer_gen == expected_lo) {
        g_live.view_passive_retry_timer_id = 0U;
        g_live.view_passive_retry_timer_gen = 0U;
        g_live.view_passive_backoff_online_gen = 0U;
        matched = !g_live.ai_io_stopping;
        if (matched) {
            g_live.view_passive_reconcile_needed = true;
        }
    }
    live_lock_release();
    if (matched) {
        live_sess_reconcile_passive_view_owner();
    }
}

static void arm_passive_view_backoff_owner(const char *reason, xiaotai_err_t err)
{
    if (!xiaotai_framework_active() || !xiaotai_on_owner()) return;

    uint32_t attempt = 0U;
    uint64_t seq = 0U;
    uint64_t armed_online_gen = 0U;
    bool arm = false;
    live_lock_acquire();
    if (passive_view_env_eligible_locked() && g_live.view_passive_retry_timer_id == 0U) {
        attempt = g_live.view_passive_retry_count;
        if (g_live.view_passive_retry_count < UINT32_MAX) ++g_live.view_passive_retry_count;
        seq = ++g_live.view_passive_retry_timer_seq;
        if (seq == 0U) seq = ++g_live.view_passive_retry_timer_seq;
        armed_online_gen = g_live.online_gen;
        arm = true;
    }
    live_lock_release();
    if (!arm) return;

    const uint32_t delay_ms = passive_view_backoff_ms(attempt);
    XIAOTAI_LOGW(LIVE_TAG, "passive view %s: err=%d attempt=%lu retry_ms=%lu",
                 reason ? reason : "retry", (int)err, (unsigned long)(attempt + 1U), (unsigned long)delay_ms);

    uint32_t tid = 0U;
    const xiaotai_err_t terr = xiaotai_timer_start(
        delay_ms, on_passive_view_retry_timeout, (void *)(uintptr_t)(uint32_t)seq, &tid);
    if (terr != XIAOTAI_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "passive view backoff timer failed: err=%d", (int)terr);
        return;
    }

    bool kept = false;
    live_lock_acquire();
    if (passive_view_env_eligible_locked() && g_live.online_gen == armed_online_gen &&
        g_live.view_passive_retry_timer_id == 0U) {
        g_live.view_passive_retry_timer_id = tid;
        g_live.view_passive_retry_timer_gen = seq;
        g_live.view_passive_backoff_online_gen = armed_online_gen;
        kept = true;
    }
    live_lock_release();
    if (!kept) {
        xiaotai_timer_cancel(tid);
    }
}

static void owner_reconcile_passive_view_job(void *ctx)
{
    (void)ctx;
    live_sess_reconcile_passive_view_owner();
}

void live_sess_schedule_passive_view_reconcile(void)
{
    bool post = false;
    live_lock_acquire();
    if (g_live.registered && !g_live.ai_io_stopping) {
        g_live.view_passive_reconcile_needed = true;
        post = xiaotai_framework_active();
    }
    live_lock_release();
    if (!post) return;
    if (xiaotai_run(owner_reconcile_passive_view_job, NULL) != XIAOTAI_OK) {
        live_sess_request_drain_retry();
    }
}

static void record_view_diag_locked(uint64_t biz_gen, xiaotai_media_status_t orig_media,
                                    xiaotai_err_t sub_err, xiaotai_err_t pump_err)
{
    if (!g_live.view_teardown_has_diag) {
        g_live.view_teardown_has_diag = true;
        g_live.view_teardown_biz_gen = biz_gen;
        g_live.view_teardown_orig_media = orig_media;
        g_live.view_teardown_sub_err = sub_err;
        g_live.view_teardown_pump_err = pump_err;
    }
}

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
    const int64_t deadline = xiaotai_time_us() + 100000LL;
    for (;;) {
        if (xiaotai_run(view_io_done_job, NULL) == XIAOTAI_OK) return;
        live_lock_acquire();
        const bool still_pending = !g_live.ai_io_stopping &&
                                   ((g_live.view_sub_done_pending && g_live.view_sub_done_rtc_gen == rtc_gen) ||
                                    (g_live.view_unsub_done_pending && g_live.view_unsub_done_rtc_gen == rtc_gen));
        live_lock_release();
        if (!still_pending || !xiaotai_framework_active() || xiaotai_time_us() >= deadline) {
            if (still_pending) {
                XIAOTAI_LOGW(LIVE_TAG, "view io done owner notify deferred to watchdog: rtc_gen=%llu",
                             (unsigned long long)rtc_gen);
            }
            return;
        }
        xiaotai_delay_ms(5U);
    }
}

void live_sess_view_exec_io_op(live_ai_io_op_t *op)
{
    if (!op) return;
    if (op->kind == LIVE_VIEW_SUBSCRIBE) {
        live_lock_acquire();
        const bool valid = !g_live.ai_io_stopping &&
                           !g_live.view_closing &&
                           g_live.view_subscribing &&
                           g_live.fg_rtc_gen == op->rtc_gen &&
                           live_snap_locked()->view.state == XIAOTAI_UI_SESSION_CONNECTING;
        if (!valid) {
            bool notify = false;
            if (g_live.fg_rtc_gen == op->rtc_gen && g_live.view_subscribing) {
                g_live.view_subscribing = false;
                if (g_live.view_closing && !g_live.ai_io_stopping) {
                    g_live.view_unsub_done_pending = true;
                    g_live.view_unsub_done_rtc_gen = op->rtc_gen;
                    notify = true;
                }
            }
            live_lock_release();
            if (notify) post_view_io_done(op->rtc_gen);
            return;
        }
        live_lock_release();

        const xiaotai_err_t serr = op->cops.rtc_subscribe_audio
            ? op->cops.rtc_subscribe_audio(op->cs, op->rtc_gen, LIVE_AUDIO_STREAM_VIEW_DOWN, true)
            : XIAOTAI_ERR_NOT_SUPPORTED;

        live_lock_acquire();
        const bool need_unsub_now = (serr == XIAOTAI_OK) &&
                                    (g_live.view_closing || g_live.ai_io_stopping ||
                                     g_live.fg_rtc_gen != op->rtc_gen ||
                                     live_snap_locked()->view.state != XIAOTAI_UI_SESSION_CONNECTING);
        live_lock_release();

        if (need_unsub_now && op->cops.rtc_subscribe_audio) {
            (void)op->cops.rtc_subscribe_audio(op->cs, op->rtc_gen, LIVE_AUDIO_STREAM_VIEW_DOWN, false);
        }

        live_lock_acquire();
        const bool match = g_live.fg_rtc_gen == op->rtc_gen;
        if (match) {
            g_live.view_subscribing = false;
            g_live.view_sub_done_pending = true;
            g_live.view_sub_done_rtc_gen = op->rtc_gen;
            g_live.view_sub_done_err = serr;
            g_live.view_sub_done_unsubscribed = need_unsub_now;
        }
        const bool should_post = match && !g_live.ai_io_stopping;
        live_lock_release();

        if (should_post) post_view_io_done(op->rtc_gen);
        return;
    }

    if (op->kind == LIVE_VIEW_UNSUBSCRIBE) {
        if (op->cops.rtc_subscribe_audio && op->cs && op->rtc_gen != 0U) {
            (void)op->cops.rtc_subscribe_audio(op->cs, op->rtc_gen, LIVE_AUDIO_STREAM_VIEW_DOWN, false);
        }
        live_lock_acquire();
        const bool match = g_live.fg_rtc_gen == op->rtc_gen;
        if (match) {
            g_live.view_unsubscribing = false;
            g_live.view_audio_subscribed = false;
            g_live.view_unsub_done_pending = true;
            g_live.view_unsub_done_rtc_gen = op->rtc_gen;
        }
        const bool should_post = match && !g_live.ai_io_stopping;
        live_lock_release();

        if (should_post) post_view_io_done(op->rtc_gen);
    }
}

/* Step ⑤ of strict live_view teardown: confirm resource lease return LAST after
 * unsub_14 -> pump_stop -> media_stop -> rtc_idle have all completed. The
 * framework atomically grants any waiting higher-priority requester upon return. */
void live_sess_complete_view_drain_owner(uint64_t rtc_gen, xiaotai_err_t drain_err)
{
    (void)drain_err;
    bool retry_answer = false;
    bool check_sys = false;
    bool need_backoff = false;
    xiaotai_err_t backoff_err = XIAOTAI_OK;

    live_lock_acquire();
    if (rtc_gen != 0U && g_live.draining_rtc_gen == rtc_gen) {
        g_live.draining_rtc_gen = 0U;
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
    }
    if (g_live.fg_rtc_gen == rtc_gen || rtc_gen == 0U) {
        g_live.fg_rtc_gen = 0U;
        g_live.fg_rtc_started = false;
        g_live.fg_has_access = false;
    }
    const bool had_visible_view = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || live_snap_locked()->view_video != 0U;
    g_live.view_audio_playback = false;
    g_live.view_audio_subscribed = false;
    g_live.view_subscribing = false;
    g_live.view_unsubscribing = false;
    g_live.view_closing = false;
    g_live.view_waiting_drain = false;
    g_live.view_passive = false;
    g_live.view_passive_online_gen = 0U;
    need_backoff = !g_live.ai_io_stopping && g_live.view_passive_backoff_on_drain;
    backoff_err = g_live.view_passive_last_err;
    g_live.view_passive_last_err = XIAOTAI_OK;
    g_live.view_sub_done_pending = false;
    g_live.view_sub_done_rtc_gen = 0U;
    g_live.view_unsub_done_pending = false;
    g_live.view_unsub_done_rtc_gen = 0U;
    g_live.view_teardown_has_diag = false;
    live_view_set_view_state_locked(XIAOTAI_UI_SESSION_IDLE);
    live_view_set_view_elapsed_s_locked(0U);
    live_view_set_view_video_locked(0U);
    live_view_set_view_talkback_locked(0U);
    g_live.view_start_us = 0;
    if (had_visible_view) live_publish_locked();
    retry_answer = !g_live.ai_io_stopping && g_live.answer_wait_lease_retry;
    check_sys = !g_live.ai_io_stopping && g_live.sys_pending != LIVE_SYS_PENDING_NONE;
    live_lock_release();

    /* Step ⑤: explicitly confirm return (or recovery if reclaimed) LAST. */
    live_sess_lease_release_owner(&g_live.view_media_lease);
    live_sess_lease_release_owner(&g_live.fg_lease);

    if (need_backoff) {
        live_lock_acquire();
        g_live.view_passive_backoff_on_drain = false;
        live_lock_release();
        arm_passive_view_backoff_owner("listen ended", backoff_err);
    }
    if (retry_answer) {
        live_sess_retry_answer_lease_owner();
    }
    if (check_sys) {
        live_sess_try_complete_pending_system_action_owner();
    }
}

/* Steps ② -> ③ -> ④ -> ⑤ of strict live_view teardown (Step ① unsub_14 already done). */
static void finish_view_teardown_owner(void)
{
    uint64_t rtc_gen = 0U;
    bool rtc_started = false;
    uint64_t biz_gen = 0U;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;
    bool stopping = false;
    bool has_diag = false;
    xiaotai_media_status_t orig_media = XIAOTAI_MEDIA_OK;
    xiaotai_err_t sub_err = XIAOTAI_OK;
    xiaotai_err_t pump_start_err = XIAOTAI_OK;

    live_lock_acquire();
    const bool open = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE ||
                      g_live.view_passive || g_live.view_closing;
    if (!open || (g_live.view_waiting_drain && !g_live.ai_io_stopping)) {
        live_lock_release();
        return;
    }
    g_live.view_waiting_drain = false;
    rtc_gen = g_live.fg_rtc_gen;
    rtc_started = g_live.fg_rtc_started ||
                  (g_live.ai_io_stopping && g_live.draining_rtc_gen == rtc_gen && rtc_gen != 0U);
    biz_gen = live_snap_locked()->view.generation;
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    stopping = g_live.ai_io_stopping;
    has_diag = g_live.view_teardown_has_diag;
    orig_media = g_live.view_teardown_orig_media;
    sub_err = g_live.view_teardown_sub_err;
    pump_start_err = g_live.view_teardown_pump_err;
    g_live.view_teardown_has_diag = false;
    ++g_sess.view_depth;
    live_lock_release();

    /* Step ②: Stop frame pump. */
    const xiaotai_err_t pump_stop_err = rtc_gen != 0U ? live_sess_stop_pump_if_running(rtc_gen) : XIAOTAI_OK;
    /* Step ③: Stop media pipeline. */
    const xiaotai_media_status_t media_stop_st = rtc_gen != 0U ? live_sess_stop_media_for_gen(rtc_gen) : XIAOTAI_MEDIA_OK;
    /* Step ④: Drain RTC_IDLE. */
    xiaotai_err_t rtc_err = XIAOTAI_OK;
    if (rtc_gen != 0U && rtc_started) {
        if (stopping) {
            for (;;) {
                rtc_err = has_cloud && cops.rtc_start
                    ? cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, rtc_gen) : XIAOTAI_OK;
                if (rtc_err != XIAOTAI_ERR_BUSY) break;
                xiaotai_delay_ms(5U);
            }
        } else {
            rtc_err = has_cloud && cops.rtc_start
                ? cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, rtc_gen) : XIAOTAI_OK;
        }
    }

    const xiaotai_err_t cloud_err = rtc_err != XIAOTAI_OK ? rtc_err : sub_err;
    const xiaotai_err_t pump_err = pump_start_err != XIAOTAI_OK ? pump_start_err : pump_stop_err;
    if (has_diag) {
        live_diag_record_media_failure(biz_gen, orig_media, media_stop_st, cloud_err, pump_err);
    }

    if (rtc_err == XIAOTAI_ERR_BUSY && !stopping && rtc_gen != 0U) {
        live_lock_acquire();
        g_live.fg_rtc_started = false;
        g_live.draining_rtc_gen = rtc_gen;
        g_live.handover_drain_err = XIAOTAI_OK;
        g_live.view_waiting_drain = true;
        live_sess_leave_view_locked();
        live_lock_release();
        live_sess_arm_drain_retry_owner();
        return;
    }

    live_sess_complete_view_drain_owner(rtc_gen, rtc_err);
    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
}

void live_sess_begin_view_teardown_owner(void)
{
    live_lock_acquire();
    const bool open = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_passive ||
                      g_live.view_closing || g_live.view_waiting_drain;
    if (!open) {
        live_lock_release();
        return;
    }
    const bool was_closing = g_live.view_closing;
    const bool was_visible = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE;
    g_live.view_closing = true;
    if (!was_closing && was_visible && !g_live.ai_io_stopping) {
        live_publish_locked();
    }

    /* Re-entrant cancel while prepare/start/pump_start is on the stack:
     * NEVER call RTC_IDLE or activity_end early; outer unwind will finish in strict order. */
    if (g_live.fg_rtc_gen != 0U && g_sess.view_starting == g_live.fg_rtc_gen) {
        live_lock_release();
        return;
    }
    /* Async subscribe(14, true) still in flight on ai_io_worker: worker will
     * see view_closing, immediately unsub 14 if subscribed, and post done. */
    if (g_live.view_subscribing) {
        live_lock_release();
        return;
    }
    /* Async unsubscribe(14, false) already in flight on ai_io_worker. */
    if (g_live.view_unsubscribing) {
        live_lock_release();
        return;
    }
    /* Waiting for BUSY RTC_IDLE drain retry (unless reset is forcing synchronous drain). */
    if (g_live.view_waiting_drain && !g_live.ai_io_stopping) {
        live_lock_release();
        return;
    }
    /* Reconcile completed async subscribe/unsubscribe before owner flush ran
     * (e.g. async lease RETURN_REQUESTED delivered ahead of view_io_done_job). */
    if (g_live.view_sub_done_pending && g_live.fg_rtc_gen != 0U &&
        g_live.view_sub_done_rtc_gen == g_live.fg_rtc_gen) {
        if (g_live.view_sub_done_err == XIAOTAI_OK && !g_live.view_sub_done_unsubscribed) {
            g_live.view_audio_subscribed = true;
        }
        g_live.view_sub_done_pending = false;
        g_live.view_sub_done_rtc_gen = 0U;
        g_live.view_sub_done_err = XIAOTAI_OK;
        g_live.view_sub_done_unsubscribed = false;
    }
    if (g_live.view_unsub_done_pending && g_live.fg_rtc_gen != 0U &&
        g_live.view_unsub_done_rtc_gen == g_live.fg_rtc_gen) {
        g_live.view_unsub_done_pending = false;
        g_live.view_unsub_done_rtc_gen = 0U;
    }

    /* Step ①: Unsubscribe stream 14 off-owner (never block owner thread). */
    const bool need_unsub = g_live.view_audio_subscribed && g_live.fg_rtc_gen != 0U &&
                            g_live.has_cloud_ops && g_live.cloud_session != NULL &&
                            g_live.cloud_ops.rtc_subscribe_audio != NULL;
    if (need_unsub) {
        if (!g_live.ai_io_stopping) {
            g_live.view_unsubscribing = true;
            live_ai_io_op_t op = {
                .kind = LIVE_VIEW_UNSUBSCRIBE,
                .biz_gen = live_snap_locked()->view.generation,
                .rtc_gen = g_live.fg_rtc_gen,
                .cs = g_live.cloud_session,
                .cops = g_live.cloud_ops,
            };
            live_lock_release();
            if (live_sess_enqueue_ai_io(&op) == XIAOTAI_OK) {
                live_sess_arm_drain_retry_owner();
                return;
            }
            live_lock_acquire();
            g_live.view_unsubscribing = false;
            if (!g_live.ai_io_stopping) {
                /* Fallback only if worker queue is unexpectedly saturated. */
                g_live.view_audio_subscribed = false;
                live_lock_release();
                finish_view_teardown_owner();
                return;
            }
        }
        /* Reset path after ai_io_worker is idle: complete Step ① before ②->⑤. */
        xiaotai_cloud_service_session *const cs = g_live.cloud_session;
        const xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        const uint64_t rtc_gen = g_live.fg_rtc_gen;
        g_live.view_audio_subscribed = false;
        live_lock_release();
        if (cs && cops.rtc_subscribe_audio && rtc_gen != 0U) {
            (void)cops.rtc_subscribe_audio(cs, rtc_gen, LIVE_AUDIO_STREAM_VIEW_DOWN, false);
        }
        finish_view_teardown_owner();
        return;
    }

    live_lock_release();
    finish_view_teardown_owner();
}

void live_sess_flush_pending_view_io_owner(void)
{
    if (!live_sess_enter_operation()) return;
    for (;;) {
        bool has_sub = false;
        bool has_unsub = false;
        uint64_t rtc_gen = 0U;
        uint64_t biz_gen = 0U;
        xiaotai_err_t sub_err = XIAOTAI_OK;
        bool already_unsub = false;
        bool closing = false;
        bool stopping = false;

        live_lock_acquire();
        if (g_live.ai_io_stopping) {
            live_lock_release();
            break;
        }
        if (g_live.view_sub_done_pending) {
            has_sub = true;
            rtc_gen = g_live.view_sub_done_rtc_gen;
            sub_err = g_live.view_sub_done_err;
            already_unsub = g_live.view_sub_done_unsubscribed;
            g_live.view_sub_done_pending = false;
            g_live.view_sub_done_rtc_gen = 0U;
            g_live.view_sub_done_err = XIAOTAI_OK;
            g_live.view_sub_done_unsubscribed = false;
            live_sess_cancel_rtc_drain_timer_if_idle_locked();
            if (rtc_gen == 0U || g_live.fg_rtc_gen != rtc_gen) {
                has_sub = false;
            } else {
                biz_gen = live_snap_locked()->view.generation;
                closing = g_live.view_closing || live_snap_locked()->view.state != XIAOTAI_UI_SESSION_CONNECTING;
                stopping = g_live.ai_io_stopping;
            }
        } else if (g_live.view_unsub_done_pending) {
            has_unsub = true;
            rtc_gen = g_live.view_unsub_done_rtc_gen;
            g_live.view_unsub_done_pending = false;
            g_live.view_unsub_done_rtc_gen = 0U;
            live_sess_cancel_rtc_drain_timer_if_idle_locked();
            if (rtc_gen == 0U || g_live.fg_rtc_gen != rtc_gen) {
                has_unsub = false;
            }
        }
        live_lock_release();

        if (!has_sub && !has_unsub) break;

        if (has_unsub) {
            finish_view_teardown_owner();
            continue;
        }

        /* Handle LIVE_VIEW_SUBSCRIBE completion on owner. */
        if (closing || stopping) {
            live_lock_acquire();
            if (g_live.fg_rtc_gen == rtc_gen) {
                g_live.view_audio_subscribed = (sub_err == XIAOTAI_OK && !already_unsub);
            }
            live_lock_release();
            live_sess_begin_view_teardown_owner();
            continue;
        }
        if (sub_err != XIAOTAI_OK) {
            live_lock_acquire();
            if (g_live.fg_rtc_gen == rtc_gen) {
                g_live.view_audio_subscribed = false;
                record_view_diag_locked(biz_gen, XIAOTAI_MEDIA_IO, sub_err, XIAOTAI_OK);
                if (g_live.view_media_lease.active) {
                    g_live.view_passive_backoff_on_drain = true;
                    g_live.view_passive_last_err = sub_err;
                }
            }
            live_lock_release();
            XIAOTAI_LOGE(LIVE_TAG,
                         "view connect failed on audio subscribe: biz_gen=%llu rtc_gen=%llu media_status=%d sub_err=%d pump_err=0",
                         (unsigned long long)biz_gen, (unsigned long long)rtc_gen,
                         (int)XIAOTAI_MEDIA_IO, (int)sub_err);
            live_sess_begin_view_teardown_owner();
            continue;
        }

        /* Stream 14 is now subscribed; verify authoritative lease usability BEFORE
         * starting the pump (zero stream-10 misplay or post-revocation pump window). */
        const bool lease_usable = live_sess_fg_lease_usable_owner();
        live_lock_acquire();
        if (!lease_usable || g_live.fg_rtc_gen != rtc_gen || g_live.view_closing || g_live.ai_io_stopping) {
            if (g_live.fg_rtc_gen == rtc_gen) g_live.view_audio_subscribed = true;
            live_lock_release();
            live_sess_begin_view_teardown_owner();
            continue;
        }
        g_live.view_audio_subscribed = true;
        g_sess.view_starting = rtc_gen;
        live_lock_release();

        const xiaotai_err_t pump_err =
            live_sess_start_pump_for_gen(rtc_gen, LIVE_AUDIO_STREAM_CALL, LIVE_VIDEO_STREAM_CAMERA);
        const bool lease_ok = live_sess_fg_lease_usable_owner();

        live_lock_acquire();
        g_sess.view_starting = 0U;
        if (pump_err == XIAOTAI_OK && lease_ok && !g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
            g_live.view_passive_retry_count = 0U;
            live_view_set_view_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
            live_view_set_view_talkback_locked((g_live.view_audio_playback && g_live.view_audio_subscribed) ? 1U : 0U);
            g_live.view_start_us = xiaotai_time_us();
            live_publish_locked();
            live_lock_release();
            continue;
        }
        if (pump_err != XIAOTAI_OK) {
            record_view_diag_locked(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_OK, pump_err);
            if (g_live.view_media_lease.active) {
                g_live.view_passive_backoff_on_drain = true;
                g_live.view_passive_last_err = pump_err;
            }
        }
        live_lock_release();
        if (pump_err != XIAOTAI_OK) {
            XIAOTAI_LOGE(LIVE_TAG,
                         "view connect failed on pump start: biz_gen=%llu rtc_gen=%llu media_status=%d sub_err=0 pump_err=%d lease_ok=%u",
                         (unsigned long long)biz_gen, (unsigned long long)rtc_gen,
                         (int)XIAOTAI_MEDIA_IO, (int)pump_err, (unsigned)lease_ok);
        } else if (!lease_ok) {
            XIAOTAI_LOGI(LIVE_TAG,
                         "view connect preempted during pump start: biz_gen=%llu rtc_gen=%llu",
                         (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
        }
        live_sess_begin_view_teardown_owner();
    }
    live_sess_leave_operation();
}

/* Enter and leave with the live lock held. Owner callbacks can synchronously
 * re-enter with CONNECTED or ENDED while prepare/start/pump runs. */
static void connect_view_locked(uint64_t biz_gen, uint64_t rtc_gen)
{
    if (g_live.ai_io_stopping || !view_connecting_locked(biz_gen, rtc_gen) ||
        g_sess.view_starting == rtc_gen || g_live.view_subscribing) return;
    ++g_sess.view_depth;
    g_sess.view_starting = rtc_gen;
    const xiaotai_video_mode_t mode = g_live.view_video_mode;
    const bool want_playback = g_live.view_audio_playback;
    xiaotai_cloud_service_session *const cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    const xiaotai_live_media_ops_t media = *live_media_ops();
    const bool has_pump = (g_live.pump_ops.start && g_live.pump_ops.stop) ||
                          (g_live.assembly.pump_start && g_live.assembly.pump_stop);
    live_lock_release();

    const xiaotai_media_config_t config = {
        .capture = true,
        .transmit = true,
        .decode_audio = want_playback,
        .playback = want_playback,
        .video = mode,
    };
    xiaotai_err_t pump_err = XIAOTAI_OK;
    xiaotai_media_status_t status;
    if (!media.prepare_profile || !media.start || !media.stop) {
        status = XIAOTAI_MEDIA_UNSUPPORTED;
    } else if (!has_pump) {
        status = XIAOTAI_MEDIA_IO;
        pump_err = XIAOTAI_ERR_INVALID_STATE;
    } else {
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        const xiaotai_media_audio_pair_t formats = {XIAOTAI_AUDIO_UP_PCMA_8K, XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS};
        xiaotai_h264_profile_t profile = config.video == XIAOTAI_VIDEO_H264 ? XIAOTAI_H264_HD_WIDE : XIAOTAI_H264_LIVE;
        status = media.prepare_audio ? media.prepare_audio(rtc_gen, &config, XIAOTAI_PLAYBACK_DEFAULT,
                                                           profile, formats) : XIAOTAI_MEDIA_UNSUPPORTED;
#else
        status = media.prepare_profile(rtc_gen, &config, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_LIVE);
#endif
    }

    const bool prepared = status == XIAOTAI_MEDIA_OK;
    bool lease_ok = true;
    live_lock_acquire();
    if (prepared && g_live.fg_rtc_gen == rtc_gen) {
        g_live.media_started = true;
        g_live.media_gen = rtc_gen;
        if (!g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
            live_lock_release();
            status = media.start(rtc_gen);
            lease_ok = live_sess_fg_lease_usable_owner();
            live_lock_acquire();
        }
    }

    if (status == XIAOTAI_MEDIA_OK && lease_ok && !g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
        if (want_playback && has_cloud) {
            /* Never block owner thread on rtc_subscribe_audio(14, true), and
             * never start the pump before stream 14 subscription succeeds. */
            g_sess.view_starting = 0U;
            g_live.view_subscribing = true;
            live_ai_io_op_t op = {
                .kind = LIVE_VIEW_SUBSCRIBE,
                .biz_gen = biz_gen,
                .rtc_gen = rtc_gen,
                .cs = cs,
                .cops = cops,
            };
            live_lock_release();
            const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
            if (qerr == XIAOTAI_OK) {
                live_sess_arm_drain_retry_owner();
            }
            live_lock_acquire();
            if (qerr != XIAOTAI_OK) {
                g_live.view_subscribing = false;
                record_view_diag_locked(biz_gen, XIAOTAI_MEDIA_IO, qerr, XIAOTAI_OK);
                if (g_live.view_media_lease.active) {
                    g_live.view_passive_backoff_on_drain = true;
                    g_live.view_passive_last_err = qerr;
                }
                live_lock_release();
                XIAOTAI_LOGE(LIVE_TAG,
                             "view connect failed enqueueing subscribe: biz_gen=%llu rtc_gen=%llu media_status=%d sub_err=%d pump_err=0",
                             (unsigned long long)biz_gen, (unsigned long long)rtc_gen,
                             (int)XIAOTAI_MEDIA_IO, (int)qerr);
                live_sess_begin_view_teardown_owner();
                live_lock_acquire();
            }
            live_sess_leave_view_locked();
            return;
        }
        /* Playback disabled or offline: no stream 14 subscribe required. */
        live_lock_release();
        pump_err = live_sess_start_pump_for_gen(rtc_gen, LIVE_AUDIO_STREAM_CALL, LIVE_VIDEO_STREAM_CAMERA);
        if (pump_err != XIAOTAI_OK) status = XIAOTAI_MEDIA_IO;
        live_lock_acquire();
    }

    g_sess.view_starting = 0U;
    if (status == XIAOTAI_MEDIA_OK && lease_ok && !g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
        g_live.view_passive_retry_count = 0U;
        live_view_set_view_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
        live_view_set_view_talkback_locked((g_live.view_audio_playback && g_live.view_audio_subscribed) ? 1U : 0U);
        g_live.view_start_us = xiaotai_time_us();
        live_publish_locked();
    } else {
        if (status != XIAOTAI_MEDIA_OK || pump_err != XIAOTAI_OK) {
            record_view_diag_locked(biz_gen, status, XIAOTAI_OK, pump_err);
            if (g_live.view_media_lease.active) {
                g_live.view_passive_backoff_on_drain = true;
                g_live.view_passive_last_err = pump_err != XIAOTAI_OK ? pump_err : XIAOTAI_FAIL;
            }
        }
        const bool media_or_pump_fail = (status != XIAOTAI_MEDIA_OK || pump_err != XIAOTAI_OK);
        live_lock_release();
        if (media_or_pump_fail) {
            XIAOTAI_LOGE(LIVE_TAG,
                         "view connect failed: biz_gen=%llu rtc_gen=%llu media_status=%d sub_err=0 pump_err=%d lease_ok=%u",
                         (unsigned long long)biz_gen, (unsigned long long)rtc_gen,
                         (int)status, (int)pump_err, (unsigned)lease_ok);
        } else if (!lease_ok) {
            XIAOTAI_LOGI(LIVE_TAG,
                         "view connect preempted: biz_gen=%llu rtc_gen=%llu",
                         (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
        }
        live_sess_begin_view_teardown_owner();
        live_lock_acquire();
    }
    live_sess_leave_view_locked();
}

void live_sess_reconcile_passive_view_owner(void)
{
    if (!xiaotai_framework_active() || !xiaotai_on_owner()) return;

    live_lock_acquire();
    const bool eligible_env = passive_view_env_eligible_locked();
    if (!eligible_env ||
        (g_live.view_passive_retry_timer_id != 0U &&
         g_live.view_passive_backoff_online_gen != g_live.online_gen)) {
        live_sess_cancel_passive_view_timer_locked();
        g_live.view_passive_retry_count = 0U;
        g_live.view_passive_backoff_on_drain = false;
        g_live.view_passive_backoff_online_gen = 0U;
    }

    if (g_live.view_passive) {
        g_live.view_passive_reconcile_needed = false;
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
        const bool keep = eligible_env && g_live.view_passive_online_gen == g_live.online_gen &&
                          !g_live.view_closing && !g_live.view_waiting_drain;
        if (!keep) {
            live_lock_release();
            live_sess_begin_view_teardown_owner();
            return;
        }
        live_lock_release();
        return;
    }

    if (!eligible_env) {
        g_live.view_passive_reconcile_needed = false;
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
        live_lock_release();
        return;
    }

    if (g_sess.view_depth != 0U || g_sess.wire_depth != 0U) {
        /* Preserve pending flag so live_sess_leave_view_locked() reschedules
         * immediately once the in-flight owner/worker wire operation exits. */
        g_live.view_passive_reconcile_needed = true;
        live_lock_release();
        return;
    }
    if (live_sess_call_end_pending_locked() || g_live.held_start.active) {
        /* Listening would take the business slot from the notice, or the link
         * from what the user asked for next. */
        g_live.view_passive_reconcile_needed = true;
        live_lock_release();
        live_sess_arm_drain_retry_owner();
        return;
    }

    g_live.view_passive_reconcile_needed = false;
    live_sess_cancel_rtc_drain_timer_if_idle_locked();

    if (live_sess_session_open_locked() ||
        g_live.draining_rtc_gen != 0U || live_sess_has_pending_view_io_locked() ||
        g_live.ai_handoff_pending || g_live.ai_handoff_wait_drain || g_live.ai_handoff_target_inflight ||
        g_live.view_passive_retry_timer_id != 0U || g_live.view_passive_backoff_on_drain ||
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        (!xiaotai_lease_idle() && !live_watch_owned_locked())) {
#else
        !xiaotai_lease_idle()) {
#endif
        live_lock_release();
        return;
    }

    ++g_sess.view_depth;
    const uint64_t online_gen = g_live.online_gen;
    xiaotai_cloud_service_session *const cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const live_sess_video_query_t query = live_media_ops()->get_preferred_video_mode;
    live_lock_release();

    const xiaotai_video_mode_t mode = live_sess_preferred_video(query);
    if (mode == XIAOTAI_VIDEO_OFF) goto done;

    live_lock_acquire();
    const uint64_t gen = live_alloc_gen_locked();
    live_lock_release();

    const xiaotai_lease_request_t req = {
        .name = "view",
        .generation = gen,
        .resources = XIAOTAI_RESOURCE_LINK,
        .may_preempt = false,
        .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
    };
    xiaotai_lease_key_t key = {0};
    if (xiaotai_lease_request(&req, &key) != XIAOTAI_OK) goto done;
    xiaotai_lease_snapshot_t lsnap = {0};
    if (xiaotai_lease_snapshot(key, &lsnap) != XIAOTAI_OK ||
        lsnap.held != XIAOTAI_RESOURCE_LINK || lsnap.pending != 0U) {
        if (lsnap.pending != 0U) (void)xiaotai_lease_cancel(key);
        else if (lsnap.held != 0U) (void)xiaotai_lease_confirm_return(key, lsnap.held);
        goto done;
    }

    live_lock_acquire();
    if (!passive_view_env_eligible_locked() || g_live.online_gen != online_gen ||
        live_sess_session_open_locked() || g_live.draining_rtc_gen != 0U ||
        g_live.view_passive_retry_timer_id != 0U) {
        live_lock_release();
        (void)xiaotai_lease_confirm_return(key, XIAOTAI_RESOURCE_LINK);
        goto done;
    }
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    /* A passive listener has not prepared its media yet. Reserve earlier
     * media IDs for any intervening sensor restarts. On promotion, the RTC
     * generation must still be strictly newer than every attempted path. */
    g_live.local_media_next = live_alloc_rtc_gen_locked(gen);
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(g_live.local_media_next + UINT32_MAX);
#else
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
#endif
    g_live.fg_lease = (live_lease_t){
        .key = key, .mask = XIAOTAI_RESOURCE_LINK, .active = true, .granted = true,
    };
    g_live.fg_lease_draining_rtc_gen = 0U;
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_rtc_started = true;
    g_live.view_passive = true;
    g_live.view_passive_online_gen = online_gen;
    g_live.view_passive_backoff_on_drain = false;
    g_live.view_passive_last_err = XIAOTAI_OK;
    g_live.view_video_mode = mode;
    g_live.view_audio_playback = false;
    g_live.view_audio_subscribed = false;
    g_live.view_subscribing = false;
    g_live.view_unsubscribing = false;
    g_live.view_closing = false;
    g_live.view_waiting_drain = false;
    g_live.view_teardown_has_diag = false;
    g_live.view_sub_done_pending = false;
    g_live.view_unsub_done_pending = false;
    live_lock_release();

    const xiaotai_err_t rerr = cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, rtc_gen);
    if (rerr == XIAOTAI_OK) {
        live_lock_acquire();
        live_sess_clear_older_draining_locked(rtc_gen);
        live_lock_release();
        XIAOTAI_LOGI(LIVE_TAG, "passive view listen started: rtc_gen=%llu", (unsigned long long)rtc_gen);
    } else {
        bool still_ours = false;
        live_lock_acquire();
        if (g_live.fg_rtc_gen == rtc_gen && g_live.view_passive &&
            !g_live.view_closing && !g_live.view_waiting_drain) {
            still_ours = true;
            g_live.fg_rtc_gen = 0U;
            g_live.fg_rtc_started = false;
            g_live.view_passive = false;
            g_live.view_passive_online_gen = 0U;
            g_live.view_passive_backoff_on_drain = true;
        }
        live_lock_release();
        if (still_ours) {
            live_sess_lease_release_owner(&g_live.fg_lease);
            live_lock_acquire();
            g_live.view_passive_backoff_on_drain = false;
            live_lock_release();
            arm_passive_view_backoff_owner("rtc_start failed", rerr);
        }
    }
done:
    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
}

void live_sess_start_view_owner(void)
{
    live_lock_acquire();
    const bool can_promote_passive =
        g_live.view_passive && !g_live.view_closing && !g_live.view_waiting_drain &&
        g_live.fg_lease.active && g_live.fg_lease.granted &&
        !g_live.fg_lease.returning && !g_live.fg_lease.reclaimed &&
        !g_live.view_media_lease.active && g_live.fg_rtc_gen != 0U;
    if (!g_live.registered || g_live.ai_io_stopping || live_sess_system_busy_locked() || g_sess.view_depth ||
        live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.view_closing || g_live.view_waiting_drain ||
        live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.pending_fg.lease.active || g_live.pending_dial.active ||
        (!can_promote_passive && g_live.fg_lease.active) ||
        (live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE && live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING)) {
        const bool offered = !g_live.ai_io_stopping && (live_snap_locked()->actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN));
        live_lock_release();
        if (offered) live_start_rejected_owner("view drain", XIAOTAI_ERR_BUSY);
        return;
    }
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (live_watch_defer_locked(can_promote_passive ? g_live.fg_rtc_gen : 0, false)) {
        live_lock_release();
        live_local_tick();
        return;
    }
#endif
    ++g_sess.view_depth;
    live_sess_cancel_passive_view_timer_locked();
    const uint64_t gen = live_alloc_gen_locked();
    const bool want_playback = !g_live.view_playback_disabled;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    const live_sess_video_query_t query = live_media_ops()->get_preferred_video_mode;
    live_lock_release();

    const xiaotai_video_mode_t mode = live_sess_preferred_video(query);
    if (mode == XIAOTAI_VIDEO_OFF) {
        live_lock_acquire();
        live_view_set_view_generation_locked(gen);
        live_publish_locked();
        live_lock_release();
        live_diag_record_media_failure(gen, XIAOTAI_MEDIA_UNSUPPORTED, XIAOTAI_MEDIA_OK, XIAOTAI_OK, XIAOTAI_OK);
        goto done;
    }
    xiaotai_err_t lease_err = XIAOTAI_OK;
    if (can_promote_passive) {
        const uint32_t media_mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_CAMERA |
                                    (want_playback ? XIAOTAI_RESOURCE_AUDIO_OUT : 0U);
        const xiaotai_lease_request_t mreq = {
            .name = "view",
            .generation = gen,
            .resources = media_mask,
            .may_preempt = false,
            .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
        };
        xiaotai_lease_key_t mkey = {0};
        lease_err = xiaotai_lease_request(&mreq, &mkey);
        if (lease_err != XIAOTAI_OK) goto rejected;
        xiaotai_lease_snapshot_t msnap = {0};
        lease_err = xiaotai_lease_snapshot(mkey, &msnap);
        if (lease_err != XIAOTAI_OK || msnap.held != media_mask || msnap.pending != 0U) {
            if (msnap.pending != 0U) (void)xiaotai_lease_cancel(mkey);
            else if (msnap.held != 0U) (void)xiaotai_lease_confirm_return(mkey, msnap.held);
            goto rejected;
        }
        live_lock_acquire();
        if (!g_live.view_passive || g_live.view_closing || g_live.view_waiting_drain ||
            !g_live.fg_lease.active || g_live.fg_lease.returning || g_live.fg_lease.reclaimed) {
            live_lock_release();
            (void)xiaotai_lease_confirm_return(mkey, media_mask);
            goto rejected;
        }
        g_live.view_passive = false;
        g_live.view_media_lease = (live_lease_t){
            .key = mkey, .mask = media_mask, .active = true, .granted = true,
        };
        g_live.view_video_mode = mode;
        g_live.view_audio_playback = want_playback;
        live_view_set_view_generation_locked(gen);
        live_view_set_view_state_locked(XIAOTAI_UI_SESSION_CONNECTING);
        live_view_set_view_video_locked(1U);
        live_publish_locked();
        live_lock_release();
        goto done;
    }
    const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_LINK |
                          (want_playback ? XIAOTAI_RESOURCE_AUDIO_OUT : 0U);
    const xiaotai_lease_request_t req = {
        .name = "view",
        .generation = gen,
        .resources = mask,
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
    };
    xiaotai_lease_key_t key = {0};
    lease_err = xiaotai_lease_request(&req, &key);
    if (lease_err != XIAOTAI_OK) goto rejected;
    xiaotai_lease_snapshot_t lsnap = {0};
    lease_err = xiaotai_lease_snapshot(key, &lsnap);
    if (lease_err != XIAOTAI_OK || lsnap.held != mask || lsnap.pending != 0U) {
        if (lsnap.pending != 0U) (void)xiaotai_lease_cancel(key);
        else if (lsnap.held != 0U) (void)xiaotai_lease_confirm_return(key, lsnap.held);
        goto rejected;
    }

    live_lock_acquire();
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = true};
    g_live.fg_lease_draining_rtc_gen = 0U;
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_rtc_started = true;
    g_live.view_video_mode = mode;
    g_live.view_audio_playback = want_playback;
    g_live.view_audio_subscribed = false;
    g_live.view_subscribing = false;
    g_live.view_unsubscribing = false;
    g_live.view_closing = false;
    g_live.view_waiting_drain = false;
    g_live.view_teardown_has_diag = false;
    g_live.view_sub_done_pending = false;
    g_live.view_unsub_done_pending = false;
    live_view_set_view_generation_locked(gen);
    live_view_set_view_state_locked(XIAOTAI_UI_SESSION_CONNECTING);
    live_view_set_view_video_locked(1U);
    live_publish_locked();
    live_lock_release();

    if (has_cloud && cops.rtc_start) {
        (void)live_sess_recheck_draining_rtc_owner();
        if (cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, rtc_gen) == XIAOTAI_OK) {
            live_lock_acquire();
            live_sess_clear_older_draining_locked(rtc_gen);
            live_lock_release();
        } else {
            live_lock_acquire();
            g_live.fg_rtc_gen = 0U;
            g_live.fg_rtc_started = false;
            g_live.view_audio_playback = false;
            g_live.view_audio_subscribed = false;
            live_view_set_view_state_locked(XIAOTAI_UI_SESSION_IDLE);
            live_view_set_view_video_locked(0U);
            live_view_set_view_talkback_locked(0U);
            live_publish_locked();
            live_lock_release();
            live_sess_lease_release_owner(&g_live.fg_lease);
        }
    }
    goto done;
rejected:
    live_start_rejected_owner("view lease", lease_err == XIAOTAI_OK ? XIAOTAI_ERR_BUSY : lease_err);
done:
    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
}

static void promote_passive_inbound_locked(uint64_t rtc_gen)
{
    if (g_live.ai_io_stopping || live_sess_system_busy_locked() ||
        !g_live.view_passive || g_live.fg_rtc_gen != rtc_gen ||
        g_live.view_closing || g_live.view_waiting_drain ||
        !g_live.fg_lease.active || !g_live.fg_lease.granted ||
        g_live.fg_lease.returning || g_live.fg_lease.reclaimed ||
        live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
        (live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE && live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        live_sess_begin_view_teardown_owner();
        return;
    }

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (live_watch_defer_locked(rtc_gen, true)) {
        live_lock_release();
        live_local_tick();
        return;
    }
#endif
    ++g_sess.view_depth;
    const uint64_t biz_gen = live_alloc_gen_locked();
    const bool want_playback = !g_live.view_playback_disabled;
    const live_sess_video_query_t query = live_media_ops()->get_preferred_video_mode;
    live_lock_release();

    const xiaotai_video_mode_t mode = live_sess_preferred_video(query);
    if (mode == XIAOTAI_VIDEO_OFF) {
        XIAOTAI_LOGW(LIVE_TAG, "passive view inbound rejected: no video mode");
        live_sess_begin_view_teardown_owner();
        live_lock_acquire();
        live_sess_leave_view_locked();
        live_lock_release();
        return;
    }

    const uint32_t media_mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_CAMERA |
                                (want_playback ? XIAOTAI_RESOURCE_AUDIO_OUT : 0U);
    const xiaotai_lease_request_t req = {
        .name = "view",
        .generation = biz_gen,
        .resources = media_mask,
        .may_preempt = false,
        .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
    };
    xiaotai_lease_key_t mkey = {0};
    xiaotai_err_t lerr = xiaotai_lease_request(&req, &mkey);
    xiaotai_lease_snapshot_t msnap = {0};
    if (lerr == XIAOTAI_OK) {
        if (xiaotai_lease_snapshot(mkey, &msnap) != XIAOTAI_OK ||
            msnap.held != media_mask || msnap.pending != 0U) {
            if (msnap.pending != 0U) (void)xiaotai_lease_cancel(mkey);
            else if (msnap.held != 0U) (void)xiaotai_lease_confirm_return(mkey, msnap.held);
            lerr = XIAOTAI_ERR_BUSY;
        }
    }
    if (lerr != XIAOTAI_OK || !live_sess_fg_lease_usable_owner()) {
        if (lerr == XIAOTAI_OK) (void)xiaotai_lease_confirm_return(mkey, media_mask);
        XIAOTAI_LOGW(LIVE_TAG, "passive view inbound rejected: media lease err=%d", (int)lerr);
        live_sess_begin_view_teardown_owner();
        live_lock_acquire();
        live_sess_leave_view_locked();
        live_lock_release();
        return;
    }

    live_lock_acquire();
    if (g_live.ai_io_stopping || live_sess_system_busy_locked() ||
        !g_live.view_passive || g_live.fg_rtc_gen != rtc_gen ||
        g_live.view_closing || g_live.view_waiting_drain ||
        !g_live.fg_lease.active || g_live.fg_lease.returning || g_live.fg_lease.reclaimed) {
        live_lock_release();
        (void)xiaotai_lease_confirm_return(mkey, media_mask);
        live_sess_begin_view_teardown_owner();
        live_lock_acquire();
        live_sess_leave_view_locked();
        live_lock_release();
        return;
    }

    g_live.view_passive = false;
    g_live.view_media_lease = (live_lease_t){
        .key = mkey, .mask = media_mask, .active = true, .granted = true,
    };
    g_live.view_video_mode = mode;
    g_live.view_audio_playback = want_playback;
    g_live.view_audio_subscribed = false;
    g_live.view_subscribing = false;
    g_live.view_unsubscribing = false;
    g_live.view_teardown_has_diag = false;
    g_live.view_sub_done_pending = false;
    g_live.view_unsub_done_pending = false;
    live_view_set_view_generation_locked(biz_gen);
    live_view_set_view_state_locked(XIAOTAI_UI_SESSION_CONNECTING);
    live_view_set_view_video_locked(1U);
    live_publish_locked();

    connect_view_locked(biz_gen, rtc_gen);
    live_sess_leave_view_locked();
    live_lock_release();
}

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
void live_watch_resume_owner(uint64_t passive, bool incoming)
{
    live_lock_acquire();
    if (g_live.local_stopping || !g_live.registered ||
        (passive && (!g_live.view_passive || g_live.fg_rtc_gen != passive))) {
        live_lock_release();
        return;
    }
    if (incoming) {
        promote_passive_inbound_locked(passive);
        return; /* promotion releases the lock */
    }
    live_lock_release();
    live_sess_start_view_owner();
}

#endif
bool live_sess_view_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!((live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_passive || g_live.view_closing) &&
          g_live.fg_rtc_gen != 0U &&
          g_live.fg_rtc_gen == ev->generation)) {
        return false;
    }
    if (g_live.view_passive && !g_live.view_closing && !g_live.view_waiting_drain) {
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY) {
            live_lock_release();
            XIAOTAI_LOGI(LIVE_TAG, "passive view listen ready: rtc_gen=%llu", (unsigned long long)ev->generation);
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
            promote_passive_inbound_locked(ev->generation);
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED ||
                   ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
            /* Ended while still passive (never reached ACTIVE): always arm bounded
             * exponential backoff, even on result==XIAOTAI_OK, to prevent 0 ms
             * RTC reconnect storms on immediate REMOTECLOSE churn. */
            g_live.view_passive_backoff_on_drain = true;
            g_live.view_passive_last_err = ev->result;
            live_lock_release();
            live_sess_begin_view_teardown_owner();
        } else {
            live_lock_release();
        }
        return true;
    }
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
        connect_view_locked(live_snap_locked()->view.generation, ev->generation);
        live_lock_release();
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED ||
               ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
        if (!g_live.view_closing && !g_live.view_waiting_drain) {
            if (live_snap_locked()->view.state == XIAOTAI_UI_SESSION_ACTIVE &&
                ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED && ev->result == XIAOTAI_OK) {
                /* Genuine normal exit from an ACTIVE live view: reset backoff and
                 * rebuild passive view listen immediately. */
                g_live.view_passive_retry_count = 0U;
                g_live.view_passive_backoff_on_drain = false;
            } else if (g_live.view_media_lease.active &&
                       live_snap_locked()->view.state != XIAOTAI_UI_SESSION_ACTIVE) {
                /* Promoted passive view ended before reaching ACTIVE: arm bounded
                 * backoff so repeated instant disconnects cannot spin at 0 ms. */
                g_live.view_passive_backoff_on_drain = true;
                g_live.view_passive_last_err = ev->result;
            }
        }
        live_lock_release();
        live_sess_begin_view_teardown_owner();
    } else {
        live_lock_release();
    }
    return true;
}

void live_sess_view_talkback_stop_action_owner(uint64_t generation)
{
    bool match = false;
    live_lock_acquire();
    if (live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE &&
        !g_live.view_closing && !g_live.view_waiting_drain &&
        live_snap_locked()->view.generation == generation) {
        match = true;
        live_view_set_view_talkback_locked(0U);
        live_publish_locked();
    }
    live_lock_release();
    if (!match) {
        live_diag_count_stale();
        return;
    }
    live_sess_begin_view_teardown_owner();
}
