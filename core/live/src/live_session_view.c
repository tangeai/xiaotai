// SPDX-License-Identifier: MIT
/* live_view and H5 stream-14 downlink talkback domain for core/desk live session. */
#include "live_local_runtime.h"
#include "live_policy.h"

#include "xiaotai/port/log.h"

#if !LIVE_LOCAL_WORKERS
/* A headless listener owns only LINK. There is no local capture worker. */
uint32_t live_watch_passive_mask_owner(void) { return 0; }
#endif

bool live_sess_has_pending_view_io_locked(void)
{
    return g_live.view.result != VIEW_EMPTY || g_live.view.unsub_done_rtc_gen != 0U ||
           g_live.view.io != VIEW_IO_IDLE;
}

#if XIAOTAI_FEATURE_LIVE_VIEW
static bool view_connecting_locked(uint64_t biz_gen, uint64_t rtc_gen)
{
    const bool media_ok = !g_live.view.media_lease.active ||
                          (g_live.view.media_lease.granted &&
                           !g_live.view.media_lease.returning && !g_live.view.media_lease.reclaimed);
    return live_snap_locked()->view.state == XIAOTAI_UI_SESSION_CONNECTING &&
           live_snap_locked()->view.generation == biz_gen && g_live.fg_rtc_gen == rtc_gen &&
           g_live.view.close == VIEW_OPEN &&
           g_live.fg_lease.active && g_live.fg_lease.granted &&
           !g_live.fg_lease.returning && !g_live.fg_lease.reclaimed && media_ok;
}
#endif

void live_sess_cancel_passive_view_timer_locked(void)
{
#if CORE_PASSIVE_LISTEN
    if (g_live.view.passive_retry_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.view.passive_retry_timer_id);
        g_live.view.passive_retry_timer_id = 0U;
    }
    g_live.view.passive_retry_timer_gen = 0U;
    g_live.view.passive_backoff_online_gen = 0U;
#endif
}

#if CORE_PASSIVE_LISTEN
static uint32_t passive_view_backoff_ms(uint32_t attempt)
{
    const unsigned shift = attempt > 5U ? 5U : (unsigned)attempt;
    const uint64_t scaled = (uint64_t)LIVE_PASSIVE_VIEW_RETRY_BASE_MS << shift;
    return (uint32_t)(scaled > LIVE_PASSIVE_VIEW_RETRY_MAX_MS ? LIVE_PASSIVE_VIEW_RETRY_MAX_MS : scaled);
}

static bool passive_view_env_eligible_locked(void)
{
    return g_live.registered && !g_live.ai.io_stopping &&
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
    if (g_live.view.passive_retry_timer_id != 0U &&
        (uint32_t)g_live.view.passive_retry_timer_gen == expected_lo) {
        g_live.view.passive_retry_timer_id = 0U;
        g_live.view.passive_retry_timer_gen = 0U;
        g_live.view.passive_backoff_online_gen = 0U;
        matched = !g_live.ai.io_stopping;
        if (matched) {
            g_live.view.reconcile_needed = true;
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
    if (passive_view_env_eligible_locked() && g_live.view.passive_retry_timer_id == 0U) {
        attempt = g_live.view.passive_retry_count;
        if (g_live.view.passive_retry_count < UINT32_MAX) ++g_live.view.passive_retry_count;
        seq = ++g_live.view.passive_retry_timer_seq;
        if (seq == 0U) seq = ++g_live.view.passive_retry_timer_seq;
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
        g_live.view.passive_retry_timer_id == 0U) {
        g_live.view.passive_retry_timer_id = tid;
        g_live.view.passive_retry_timer_gen = seq;
        g_live.view.passive_backoff_online_gen = armed_online_gen;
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
#endif

void live_sess_schedule_passive_view_reconcile(void)
{
#if CORE_PASSIVE_LISTEN
    bool post = false;
    live_lock_acquire();
    if (g_live.registered && !g_live.ai.io_stopping) {
        g_live.view.reconcile_needed = true;
        post = xiaotai_framework_active();
    }
    live_lock_release();
    if (!post) return;
    if (xiaotai_run(owner_reconcile_passive_view_job, NULL) != XIAOTAI_OK) {
        live_sess_request_drain_retry();
    }
#endif
}

#if XIAOTAI_FEATURE_LIVE_VIEW
static void record_view_diag_locked(uint64_t biz_gen, xiaotai_media_status_t orig_media,
                                    xiaotai_err_t sub_err, xiaotai_err_t pump_err)
{
    if (!g_live.view.teardown_has_diag) {
        g_live.view.teardown_has_diag = true;
        g_live.view.teardown_biz_gen = biz_gen;
        g_live.view.teardown_orig_media = orig_media;
        g_live.view.teardown_sub_err = sub_err;
        g_live.view.teardown_pump_err = pump_err;
    }
}

/* Step ⑤ of strict live_view teardown: confirm resource lease return LAST after
 * unsub_14 -> pump_stop -> media_stop -> rtc_idle have all completed. The
 * framework atomically grants any waiting higher-priority requester upon return. */
#endif

void live_sess_complete_view_drain_owner(uint64_t rtc_gen, xiaotai_err_t drain_err)
{
#if CORE_PASSIVE_LISTEN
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
    g_live.view.audio = VIEW_SILENT;
    g_live.view.io = VIEW_IO_IDLE;
    g_live.view.close = VIEW_OPEN;
    g_live.view.role = VIEW_FOREGROUND;
    g_live.view.passive_online_gen = 0U;
    need_backoff = !g_live.ai.io_stopping && g_live.view.backoff_on_drain;
    backoff_err = g_live.view.passive_last_err;
    g_live.view.passive_last_err = XIAOTAI_OK;
    g_live.view.result = VIEW_EMPTY;
    g_live.view.sub_done_rtc_gen = 0U;
    g_live.view.unsub_done_rtc_gen = 0U;
    g_live.view.teardown_has_diag = false;
    live_view_set_view_state_locked(XIAOTAI_UI_SESSION_IDLE);
    live_view_set_view_elapsed_s_locked(0U);
    live_view_set_view_video_locked(0U);
    live_view_set_view_talkback_locked(0U);
    g_live.view.start_us = 0;
    const int64_t release_start = g_live.view.release_start_us;
    g_live.view.release_start_us = 0;
    if (had_visible_view) live_publish_locked();
    retry_answer = !g_live.ai.io_stopping && g_live.call.lease_retry;
    check_sys = !g_live.ai.io_stopping && g_live.sys_pending != SYS_IDLE;
    live_lock_release();

    /* Step ⑤: explicitly confirm return (or recovery if reclaimed) LAST. */
    live_sess_lease_release_owner(&g_live.view.media_lease);
    live_sess_lease_release_owner(&g_live.fg_lease);
    if (had_visible_view) {
        const int64_t done = xiaotai_time_us();
        XIAOTAI_LOGI(LIVE_TAG, "view release rtc_gen=%llu rtc_err=%d t_release=%lld t_done=%lld elapsed_us=%lld",
                     (unsigned long long)rtc_gen, (int)drain_err, (long long)release_start, (long long)done,
                     (long long)(done - release_start));
    }

    if (need_backoff) {
        live_lock_acquire();
        g_live.view.backoff_on_drain = false;
        live_lock_release();
        arm_passive_view_backoff_owner("listen ended", backoff_err);
    }
    if (retry_answer) {
        live_sess_retry_answer_lease_owner();
    }
    if (check_sys) {
        live_sess_try_complete_pending_system_action_owner();
    }
#else
    (void)rtc_gen;
    (void)drain_err;
#endif
}

/* Steps ② -> ③ -> ④ -> ⑤ of strict live_view teardown (Step ① unsub_14 already done). */
#if CORE_PASSIVE_LISTEN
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
                      view_is_standby(g_live.view.role) || g_live.view.close != VIEW_OPEN;
    if (!open || (g_live.view.close == VIEW_DRAINING && !g_live.ai.io_stopping)) {
        live_lock_release();
        return;
    }
    if (g_live.view.close == VIEW_DRAINING) g_live.view.close = VIEW_CLOSING;
    rtc_gen = g_live.fg_rtc_gen;
    rtc_started = g_live.fg_rtc_started ||
                  (g_live.ai.io_stopping && g_live.draining_rtc_gen == rtc_gen && rtc_gen != 0U);
    const bool stop_media = rtc_gen != 0U &&
        (!view_is_standby(g_live.view.role) || g_live.view.video_mode != XIAOTAI_VIDEO_OFF);
    biz_gen = live_snap_locked()->view.generation;
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    stopping = g_live.ai.io_stopping;
    has_diag = g_live.view.teardown_has_diag;
    orig_media = g_live.view.teardown_orig_media;
    sub_err = g_live.view.teardown_sub_err;
    pump_start_err = g_live.view.teardown_pump_err;
    g_live.view.teardown_has_diag = false;
    ++g_sess.view_depth;
    live_lock_release();

    /* Step ②: Stop frame pump. */
    const xiaotai_err_t pump_stop_err = stop_media ? live_sess_stop_pump_if_running(rtc_gen) : XIAOTAI_OK;
    /* Step ③: Stop media pipeline. */
    const xiaotai_media_status_t media_stop_st = stop_media ? live_sess_stop_media_for_gen(rtc_gen) : XIAOTAI_MEDIA_OK;
    /* Step ④: Drain RTC_IDLE. */
    xiaotai_err_t rtc_err = XIAOTAI_OK;
    if (rtc_gen != 0U && rtc_started) {
        rtc_err = has_cloud && cops.rtc_start
            ? cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, rtc_gen) : XIAOTAI_OK;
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
        g_live.call.handover_drain_err = XIAOTAI_OK;
        g_live.view.close = VIEW_DRAINING;
        live_sess_leave_view_locked();
        live_lock_release();
        live_sess_arm_drain_retry_owner();
        return;
    }

    live_sess_complete_view_drain_owner(rtc_gen, rtc_err);
    live_lock_acquire();
    /* Reset drains the retained cloud handle after the last wire worker
     * releases BUSINESS. Keep it separate from the retired view state. */
    if (stopping && rtc_err == XIAOTAI_ERR_BUSY) g_live.draining_rtc_gen = rtc_gen;
    live_sess_leave_view_locked();
    live_lock_release();
}
#endif

void live_sess_begin_view_teardown_owner(void)
{
#if CORE_PASSIVE_LISTEN
    live_lock_acquire();
    const bool open = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || view_is_standby(g_live.view.role) ||
                      g_live.view.close != VIEW_OPEN;
    if (!open) {
        live_lock_release();
        return;
    }
    const bool was_closing = g_live.view.close != VIEW_OPEN;
    if (!was_closing) g_live.view.release_start_us = xiaotai_time_us();
    const bool was_visible = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE;
    if (!view_is_standby(g_live.view.role) || g_live.view.video_mode != XIAOTAI_VIDEO_OFF)
        live_sess_hold_final_audio_locked(g_live.fg_rtc_gen);
    g_live.view.close = view_close(g_live.view.close);
    if (!was_closing && was_visible && !g_live.ai.io_stopping) {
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
    if (g_live.view.io == VIEW_SUBSCRIBE) {
        live_lock_release();
        return;
    }
    /* Async unsubscribe(14, false) already in flight on ai_io_worker. */
    if (g_live.view.io == VIEW_UNSUBSCRIBE) {
        live_lock_release();
        return;
    }
    /* Waiting for BUSY RTC_IDLE drain retry (unless reset is forcing synchronous drain). */
    if (g_live.view.close == VIEW_DRAINING && !g_live.ai.io_stopping) {
        live_lock_release();
        return;
    }
    /* Reconcile completed async subscribe/unsubscribe before owner flush ran
     * (e.g. async lease RETURN_REQUESTED delivered ahead of view_io_done_job). */
    if (g_live.view.result != VIEW_EMPTY && g_live.fg_rtc_gen != 0U &&
        g_live.view.sub_done_rtc_gen == g_live.fg_rtc_gen) {
        if (g_live.view.sub_done_err == XIAOTAI_OK && g_live.view.result != VIEW_REVERTED) {
            g_live.view.audio = VIEW_SUBSCRIBED;
        }
        g_live.view.result = VIEW_EMPTY;
        g_live.view.sub_done_rtc_gen = 0U;
        g_live.view.sub_done_err = XIAOTAI_OK;
    }
    if (g_live.view.unsub_done_rtc_gen != 0U && g_live.fg_rtc_gen != 0U &&
        g_live.view.unsub_done_rtc_gen == g_live.fg_rtc_gen) {
        g_live.view.unsub_done_rtc_gen = 0U;
    }

    /* Step ①: Unsubscribe stream 14 off-owner (never block owner thread). */
    const bool need_unsub = view_talkback(g_live.view.audio) && g_live.fg_rtc_gen != 0U &&
                            g_live.has_cloud_ops && g_live.cloud_session != NULL &&
                            g_live.cloud_ops.rtc_subscribe_audio != NULL;
    if (need_unsub) {
        if (!g_live.ai.io_stopping) {
            g_live.view.io = VIEW_UNSUBSCRIBE;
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
            g_live.view.io = VIEW_IO_IDLE;
            if (!g_live.ai.io_stopping) {
                /* Fallback only if worker queue is unexpectedly saturated. */
                g_live.view.audio = VIEW_PLAYBACK;
                live_lock_release();
                finish_view_teardown_owner();
                return;
            }
        }
        /* Reset path after ai_io_worker is idle: complete Step ① before ②->⑤. */
        xiaotai_cloud_service_session *const cs = g_live.cloud_session;
        const xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        const uint64_t rtc_gen = g_live.fg_rtc_gen;
        g_live.view.audio = VIEW_PLAYBACK;
        live_lock_release();
        if (cs && cops.rtc_subscribe_audio && rtc_gen != 0U) {
            (void)live_view_subscription(&cops, cs, rtc_gen, false);
        }
        finish_view_teardown_owner();
        return;
    }

    live_lock_release();
    finish_view_teardown_owner();
#endif
}

void live_sess_flush_pending_view_io_owner(void)
{
#if XIAOTAI_FEATURE_LIVE_VIEW
    if (!live_sess_enter_operation()) return;
    for (;;) {
        bool has_sub = false;
        bool has_unsub = false;
        uint64_t rtc_gen = 0U;
        uint64_t biz_gen = 0U;
        xiaotai_err_t sub_err = XIAOTAI_OK;
        bool already_unsub = false;
        bool closing = false;

        live_lock_acquire();
        if (g_live.ai.io_stopping) {
            live_lock_release();
            break;
        }
        if (g_live.view.result != VIEW_EMPTY) {
            has_sub = true;
            rtc_gen = g_live.view.sub_done_rtc_gen;
            sub_err = g_live.view.sub_done_err;
            already_unsub = g_live.view.result == VIEW_REVERTED;
            g_live.view.result = VIEW_EMPTY;
            g_live.view.sub_done_rtc_gen = 0U;
            g_live.view.sub_done_err = XIAOTAI_OK;
            live_sess_cancel_rtc_drain_timer_if_idle_locked();
            if (rtc_gen == 0U || g_live.fg_rtc_gen != rtc_gen) {
                has_sub = false;
            } else {
                biz_gen = live_snap_locked()->view.generation;
                closing = g_live.view.close != VIEW_OPEN || live_snap_locked()->view.state != XIAOTAI_UI_SESSION_CONNECTING;
            }
        } else if (g_live.view.unsub_done_rtc_gen != 0U) {
            has_unsub = true;
            rtc_gen = g_live.view.unsub_done_rtc_gen;
            g_live.view.unsub_done_rtc_gen = 0U;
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
        if (closing) {
            live_lock_acquire();
            if (g_live.fg_rtc_gen == rtc_gen) {
                if (sub_err == XIAOTAI_OK && !already_unsub) g_live.view.audio = VIEW_SUBSCRIBED;
                else g_live.view.audio = VIEW_PLAYBACK;
            }
            live_lock_release();
            live_sess_begin_view_teardown_owner();
            continue;
        }
        if (sub_err != XIAOTAI_OK) {
            live_lock_acquire();
            if (g_live.fg_rtc_gen == rtc_gen) {
                g_live.view.audio = VIEW_PLAYBACK;
                record_view_diag_locked(biz_gen, XIAOTAI_MEDIA_IO, sub_err, XIAOTAI_OK);
                if (g_live.view.media_lease.active) {
                    g_live.view.backoff_on_drain = true;
                    g_live.view.passive_last_err = sub_err;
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
        if (!lease_usable || g_live.fg_rtc_gen != rtc_gen || g_live.view.close != VIEW_OPEN || g_live.ai.io_stopping) {
            if (g_live.fg_rtc_gen == rtc_gen) g_live.view.audio = VIEW_SUBSCRIBED;
            live_lock_release();
            live_sess_begin_view_teardown_owner();
            continue;
        }
        g_live.view.audio = VIEW_SUBSCRIBED;
        g_sess.view_starting = rtc_gen;
        live_lock_release();

        const xiaotai_err_t pump_err =
            live_sess_start_pump_for_gen(rtc_gen, LIVE_AUDIO_STREAM_CALL, LIVE_VIDEO_STREAM_CAMERA);
        const bool lease_ok = live_sess_fg_lease_usable_owner();

        live_lock_acquire();
        g_sess.view_starting = 0U;
        if (pump_err == XIAOTAI_OK && lease_ok && !g_live.ai.io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
            g_live.view.passive_retry_count = 0U;
            live_view_set_view_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
            live_view_set_view_talkback_locked(view_talkback(g_live.view.audio));
            g_live.view.start_us = xiaotai_time_us();
            live_publish_locked();
            live_lock_release();
            continue;
        }
        if (pump_err != XIAOTAI_OK) {
            record_view_diag_locked(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_OK, pump_err);
            if (g_live.view.media_lease.active) {
                g_live.view.backoff_on_drain = true;
                g_live.view.passive_last_err = pump_err;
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
#endif
}

/* Enter and leave with the live lock held. Owner callbacks can synchronously
 * re-enter with CONNECTED or ENDED while prepare/start/pump runs. */
#if XIAOTAI_FEATURE_LIVE_VIEW
static void connect_view_locked(uint64_t biz_gen, uint64_t rtc_gen)
{
    if (g_live.ai.io_stopping || !view_connecting_locked(biz_gen, rtc_gen) ||
        g_sess.view_starting == rtc_gen || g_live.view.io == VIEW_SUBSCRIBE) return;
    ++g_sess.view_depth;
    g_sess.view_starting = rtc_gen;
    const xiaotai_video_mode_t mode = g_live.view.video_mode;
    const bool want_playback = g_live.view.audio != VIEW_SILENT;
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
    live_ring_stop_owner();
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
    if (!prepared) live_ring_start_owner();
    bool lease_ok = true;
    live_lock_acquire();
    if (prepared && g_live.fg_rtc_gen == rtc_gen) {
        g_live.media_gen = rtc_gen;
        if (!g_live.ai.io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
            live_lock_release();
            status = media.start(rtc_gen);
            if (status == XIAOTAI_MEDIA_OK && want_playback) live_ring_start_owner();
            lease_ok = live_sess_fg_lease_usable_owner();
            live_lock_acquire();
        }
    }

    if (status == XIAOTAI_MEDIA_OK && lease_ok && !g_live.ai.io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
        if (want_playback && has_cloud) {
            /* Never block owner thread on rtc_subscribe_audio(14, true), and
             * never start the pump before stream 14 subscription succeeds. */
            g_sess.view_starting = 0U;
            g_live.view.io = VIEW_SUBSCRIBE;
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
                g_live.view.io = VIEW_IO_IDLE;
                record_view_diag_locked(biz_gen, XIAOTAI_MEDIA_IO, qerr, XIAOTAI_OK);
                if (g_live.view.media_lease.active) {
                    g_live.view.backoff_on_drain = true;
                    g_live.view.passive_last_err = qerr;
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
    if (status == XIAOTAI_MEDIA_OK && lease_ok && !g_live.ai.io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
        g_live.view.passive_retry_count = 0U;
        live_view_set_view_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
        live_view_set_view_talkback_locked(view_talkback(g_live.view.audio));
        g_live.view.start_us = xiaotai_time_us();
        live_publish_locked();
    } else {
        if (status != XIAOTAI_MEDIA_OK || pump_err != XIAOTAI_OK) {
            record_view_diag_locked(biz_gen, status, XIAOTAI_OK, pump_err);
            if (g_live.view.media_lease.active) {
                g_live.view.backoff_on_drain = true;
                g_live.view.passive_last_err = pump_err != XIAOTAI_OK ? pump_err : XIAOTAI_FAIL;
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
#endif

#if CORE_PASSIVE_LISTEN
/* A listener competes at the background default (1). Only a real
 * viewer or connected controller uses the product's view priority. */
static xiaotai_err_t request_view_lease(uint64_t generation, uint32_t mask, xiaotai_lease_key_t *key)
{
    const xiaotai_lease_request_t req = {
        .name = mask == XIAOTAI_RESOURCE_LINK ? "standby" : "view",
        .generation = generation,
        .resources = mask,
        .may_preempt = false,
        .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
    };
    return xiaotai_lease_request(&req, key);
}

/* Transfer only our own LINK in one owner turn. Reserve the successor
 * before relinquishing the listener so the same RTC remains exclusive
 * throughout, without an idle edge or a second transport startup. */
static bool promote_view_link_locked(void)
{
    live_lease_t *link = &g_live.fg_lease;
    xiaotai_lease_snapshot_t snap;
    if (!view_can_promote(g_live.view.close, g_live.view.role) ||
        !link->active || !link->granted || link->returning || link->reclaimed ||
        xiaotai_lease_snapshot(link->key, &snap) || snap.held != XIAOTAI_RESOURCE_LINK ||
        snap.returning || snap.pending || snap.recovering) return false;

    const xiaotai_lease_request_t req = {
        .name = "view", .generation = link->key.generation,
        .resources = XIAOTAI_RESOURCE_LINK, .may_preempt = true,
        .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
    };
    xiaotai_lease_key_t next;
    const xiaotai_err_t err = xiaotai_lease_request(&req, &next);
#ifndef HAS_GENERATED_POLICY
    /* Standalone clients without a priority table give both names rank 1.
     * A refused self-upgrade must not disconnect an uncontested link.
     * Retain only the original grant, without gaining any priority. */
    if (err == XIAOTAI_ERR_BUSY && !xiaotai_quiesced() && !xiaotai_restart_pending())
        return !xiaotai_lease_snapshot(link->key, &snap) && snap.held == req.resources &&
               !snap.pending && !snap.returning && !snap.recovering;
#endif
    if (err) return false;
    if (xiaotai_lease_confirm_return(link->key, req.resources)) {
        (void)xiaotai_lease_cancel(next);
        return false;
    }
    /* The sole conflicting bit has been returned, granting next. Queued
     * notifications for the old key can no longer tear down this RTC. */
    link->key = next;
    link->granted = !xiaotai_lease_snapshot(next, &snap) && snap.held == req.resources &&
                    !snap.pending && !snap.returning && !snap.recovering;
    return link->granted;
}
#endif

void live_sess_reconcile_passive_view_owner(void)
{
#if CORE_PASSIVE_LISTEN
    if (!xiaotai_framework_active() || !xiaotai_on_owner()) return;
    live_lock_acquire();
    const bool eligible_env = passive_view_env_eligible_locked();
    if (!eligible_env ||
        (g_live.view.passive_retry_timer_id != 0U &&
         g_live.view.passive_backoff_online_gen != g_live.online_gen)) {
        live_sess_cancel_passive_view_timer_locked();
        g_live.view.passive_retry_count = 0U;
        g_live.view.backoff_on_drain = false;
        g_live.view.passive_backoff_online_gen = 0U;
    }

    /* Promotion keeps the listener's login generation. Once that login is
     * gone the peer may never send ENDED, and its RTC blocks the next login. */
    const bool stale_listener = g_live.view.passive_online_gen != 0U &&
                                g_live.view.passive_online_gen != g_live.online_gen;
    if (view_is_standby(g_live.view.role) || (stale_listener && g_live.view.close == VIEW_OPEN)) {
        g_live.view.reconcile_needed = false;
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
        const bool keep = eligible_env && g_live.view.passive_online_gen == g_live.online_gen &&
                          g_live.view.close == VIEW_OPEN;
        if (!keep) {
            live_lock_release();
            live_sess_begin_view_teardown_owner();
            return;
        }
        live_lock_release();
        return;
    }

    if (!eligible_env) {
        g_live.view.reconcile_needed = false;
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
        live_lock_release();
        return;
    }

    if (g_sess.view_depth != 0U || g_sess.wire_depth != 0U) {
        /* Preserve pending flag so live_sess_leave_view_locked() reschedules
         * immediately once the in-flight owner/worker wire operation exits. */
        g_live.view.reconcile_needed = true;
        live_lock_release();
        return;
    }
    if (live_sess_call_end_pending_locked() || g_live.held_start.active) {
        /* Listening would take the business slot from the notice, or the link
         * from what the user asked for next. */
        g_live.view.reconcile_needed = true;
        live_lock_release();
        live_sess_arm_drain_retry_owner();
        return;
    }

    g_live.view.reconcile_needed = false;
    live_sess_cancel_rtc_drain_timer_if_idle_locked();

    if (live_sess_session_open_locked() ||
        g_live.draining_rtc_gen != 0U || live_sess_has_pending_view_io_locked() ||
        g_live.ai.transfer != AI_FREE || g_live.ai.target == AI_INFLIGHT ||
        g_live.view.passive_retry_timer_id != 0U || g_live.view.backoff_on_drain ||
        (!xiaotai_lease_idle() && !live_watch_owned_locked())) {
        live_lock_release();
        return;
    }

    ++g_sess.view_depth;
    const uint64_t online_gen = g_live.online_gen;
    xiaotai_cloud_service_session *const cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const live_sess_video_query_t query = XIAOTAI_FEATURE_LIVE_VIEW ? live_media_ops()->get_preferred_video_mode : NULL;
    live_lock_release();

    const xiaotai_video_mode_t mode = live_sess_preferred_video(query);
    if (mode == XIAOTAI_VIDEO_OFF && !XIAOTAI_FEATURE_REMOTE_CONTROL) goto done;

    live_lock_acquire();
    const uint64_t gen = live_alloc_gen_locked();
    live_lock_release();

    xiaotai_lease_key_t key = {0};
    if (request_view_lease(gen, XIAOTAI_RESOURCE_LINK, &key) != XIAOTAI_OK) goto done;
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
        g_live.view.passive_retry_timer_id != 0U) {
        live_lock_release();
        (void)xiaotai_lease_confirm_return(key, XIAOTAI_RESOURCE_LINK);
        goto done;
    }
    const uint64_t rtc_gen = live_passive_rtc_gen_locked(gen);
    g_live.fg_lease = (live_lease_t){
        .key = key, .mask = XIAOTAI_RESOURCE_LINK, .active = true, .granted = true,
    };
    g_live.fg_lease_draining_rtc_gen = 0U;
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_rtc_started = true;
    g_live.view.role = VIEW_STANDBY;
    g_live.view.passive_online_gen = online_gen;
    g_live.view.backoff_on_drain = false;
    g_live.view.passive_last_err = XIAOTAI_OK;
    g_live.view.video_mode = mode;
    g_live.view.audio = VIEW_SILENT;
    g_live.view.io = VIEW_IO_IDLE;
    g_live.view.close = VIEW_OPEN;
    g_live.view.teardown_has_diag = false;
    g_live.view.result = VIEW_EMPTY;
    g_live.view.unsub_done_rtc_gen = 0U;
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
        if (g_live.fg_rtc_gen == rtc_gen && view_is_standby(g_live.view.role) &&
            g_live.view.close == VIEW_OPEN) {
            still_ours = true;
            g_live.fg_rtc_gen = 0U;
            g_live.fg_rtc_started = false;
            g_live.view.role = VIEW_FOREGROUND;
            g_live.view.passive_online_gen = 0U;
            g_live.view.backoff_on_drain = true;
        }
        live_lock_release();
        if (still_ours) {
            live_sess_lease_release_owner(&g_live.fg_lease);
            live_lock_acquire();
            g_live.view.backoff_on_drain = false;
            live_lock_release();
            arm_passive_view_backoff_owner("rtc_start failed", rerr);
        }
    }
done:
    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
#endif
}

void live_sess_start_view_owner(void)
{
#if XIAOTAI_FEATURE_LIVE_VIEW
    live_lock_acquire();
    const bool can_promote_passive =
        view_can_promote(g_live.view.close, g_live.view.role) &&
        g_live.fg_lease.active && g_live.fg_lease.granted &&
        !g_live.fg_lease.returning && !g_live.fg_lease.reclaimed &&
        !g_live.view.media_lease.active && g_live.fg_rtc_gen != 0U;
    if (!g_live.registered || g_live.ai.io_stopping || live_sess_system_busy_locked() || g_sess.view_depth ||
        live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.view.close != VIEW_OPEN ||
        live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.pending_fg.lease.active || g_live.call.pending_dial.active ||
        (!can_promote_passive && g_live.fg_lease.active) ||
        (live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE && live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING)) {
        const bool offered = !g_live.ai.io_stopping && (live_snap_locked()->actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN));
        live_lock_release();
        if (offered) live_start_rejected_owner("view drain", XIAOTAI_ERR_BUSY);
        return;
    }
    if (live_watch_defer_locked(can_promote_passive ? g_live.fg_rtc_gen : 0, false)) {
        live_lock_release();
        live_local_tick();
        return;
    }
    ++g_sess.view_depth;
    live_sess_cancel_passive_view_timer_locked();
    const uint64_t gen = live_alloc_gen_locked();
    const bool want_playback = !g_live.view.playback_disabled;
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
        xiaotai_lease_key_t mkey = {0};
        lease_err = request_view_lease(gen, media_mask, &mkey);
        if (lease_err != XIAOTAI_OK) goto rejected;
        xiaotai_lease_snapshot_t msnap = {0};
        lease_err = xiaotai_lease_snapshot(mkey, &msnap);
        if (lease_err != XIAOTAI_OK || msnap.held != media_mask || msnap.pending != 0U) {
            if (msnap.pending != 0U) (void)xiaotai_lease_cancel(mkey);
            else if (msnap.held != 0U) (void)xiaotai_lease_confirm_return(mkey, msnap.held);
            goto rejected;
        }
        live_lock_acquire();
        if (!promote_view_link_locked()) {
            const bool lost_link = !g_live.fg_lease.granted;
            live_lock_release();
            (void)xiaotai_lease_confirm_return(mkey, media_mask);
            if (lost_link) live_sess_begin_view_teardown_owner();
            goto rejected;
        }
        g_live.view.role = VIEW_FOREGROUND;
        g_live.view.media_lease = (live_lease_t){
            .key = mkey, .mask = media_mask, .active = true, .granted = true,
        };
        g_live.view.video_mode = mode;
        g_live.view.audio = want_playback ? VIEW_PLAYBACK : VIEW_SILENT;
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
    g_live.view.video_mode = mode;
    g_live.view.audio = want_playback ? VIEW_PLAYBACK : VIEW_SILENT;
    g_live.view.io = VIEW_IO_IDLE;
    g_live.view.close = VIEW_OPEN;
    g_live.view.teardown_has_diag = false;
    g_live.view.result = VIEW_EMPTY;
    g_live.view.unsub_done_rtc_gen = 0U;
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
            g_live.view.audio = VIEW_SILENT;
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
#endif
}

void live_promote_passive_inbound_locked(uint64_t rtc_gen)
{
#if XIAOTAI_FEATURE_LIVE_VIEW
    if (g_live.ai.io_stopping || live_sess_system_busy_locked() ||
        !view_can_promote(g_live.view.close, g_live.view.role) || g_live.fg_rtc_gen != rtc_gen ||
        !g_live.fg_lease.active || !g_live.fg_lease.granted ||
        g_live.fg_lease.returning || g_live.fg_lease.reclaimed ||
        live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
        (live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE && live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        live_sess_begin_view_teardown_owner();
        return;
    }

    if (live_watch_defer_locked(rtc_gen, true)) {
        live_lock_release();
        live_local_tick();
        return;
    }
    ++g_sess.view_depth;
    const uint64_t biz_gen = live_alloc_gen_locked();
    const bool want_playback = !g_live.view.playback_disabled;
    const live_sess_video_query_t query = live_media_ops()->get_preferred_video_mode;
    live_lock_release();

    const xiaotai_video_mode_t mode = live_sess_preferred_video(query);
    if (mode == XIAOTAI_VIDEO_OFF) {
        if (!XIAOTAI_FEATURE_REMOTE_CONTROL) {
            XIAOTAI_LOGW(LIVE_TAG, "passive view inbound rejected: no video mode");
            live_sess_begin_view_teardown_owner();
        }
        live_lock_acquire();
        if (XIAOTAI_FEATURE_REMOTE_CONTROL && g_live.fg_rtc_gen == rtc_gen &&
            view_can_promote(g_live.view.close, g_live.view.role)) {
            if (promote_view_link_locked()) {
                g_live.view.video_mode = XIAOTAI_VIDEO_OFF;
                g_live.view.role = VIEW_CONTROL_CONNECTED;
            } else {
                live_lock_release();
                live_sess_begin_view_teardown_owner();
                live_lock_acquire();
            }
        }
        live_sess_leave_view_locked();
        live_lock_release();
        return;
    }

    const uint32_t media_mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_CAMERA |
                                (want_playback ? XIAOTAI_RESOURCE_AUDIO_OUT : 0U);
    xiaotai_lease_key_t mkey = {0};
    xiaotai_err_t lerr = request_view_lease(biz_gen, media_mask, &mkey);
    if (lerr == XIAOTAI_OK) {
        xiaotai_lease_snapshot_t msnap = {0};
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
    if (g_live.ai.io_stopping || live_sess_system_busy_locked() ||
        g_live.fg_rtc_gen != rtc_gen || !promote_view_link_locked()) {
        live_lock_release();
        (void)xiaotai_lease_confirm_return(mkey, media_mask);
        live_sess_begin_view_teardown_owner();
        live_lock_acquire();
        live_sess_leave_view_locked();
        live_lock_release();
        return;
    }

    g_live.view.role = VIEW_FOREGROUND;
    g_live.view.media_lease = (live_lease_t){
        .key = mkey, .mask = media_mask, .active = true, .granted = true,
    };
    g_live.view.video_mode = mode;
    g_live.view.audio = want_playback ? VIEW_PLAYBACK : VIEW_SILENT;
    g_live.view.io = VIEW_IO_IDLE;
    g_live.view.teardown_has_diag = false;
    g_live.view.result = VIEW_EMPTY;
    g_live.view.unsub_done_rtc_gen = 0U;
    live_view_set_view_generation_locked(biz_gen);
    live_view_set_view_state_locked(XIAOTAI_UI_SESSION_CONNECTING);
    live_view_set_view_video_locked(1U);
    live_publish_locked();

    connect_view_locked(biz_gen, rtc_gen);
    live_sess_leave_view_locked();
    live_lock_release();
#else
    (void)rtc_gen;
    live_lock_release(); /* The caller always transfers the lock. */
#endif
}

#if CORE_PASSIVE_LISTEN
bool live_sess_view_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!((live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || view_is_standby(g_live.view.role) || g_live.view.close != VIEW_OPEN) &&
          g_live.fg_rtc_gen != 0U &&
          g_live.fg_rtc_gen == ev->generation)) {
        return false;
    }
    if (g_live.view.close == VIEW_OPEN && view_is_standby(g_live.view.role)) {
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY) {
            g_live.view.passive_retry_count = 0U;
            live_lock_release();
            XIAOTAI_LOGI(LIVE_TAG, "passive view listen ready: rtc_gen=%llu", (unsigned long long)ev->generation);
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
            if (g_live.view.video_mode == XIAOTAI_VIDEO_OFF) {
                const bool connected = g_live.view.role == VIEW_CONTROL_CONNECTED || promote_view_link_locked();
                if (connected) g_live.view.role = VIEW_CONTROL_CONNECTED;
                live_lock_release();
                if (!connected) live_sess_begin_view_teardown_owner();
            } else {
                live_promote_passive_inbound_locked(ev->generation);
            }
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED ||
                   ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
            /* Control has no visible ACTIVE phase. Only a clean end after
             * CONNECTED should bypass the retry delay for failed listeners. */
            const bool normal = g_live.view.role == VIEW_CONTROL_CONNECTED &&
                                ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED && ev->result == XIAOTAI_OK;
            if (normal) g_live.view.passive_retry_count = 0U;
            g_live.view.backoff_on_drain = !normal;
            g_live.view.passive_last_err = ev->result;
            live_lock_release();
            live_sess_begin_view_teardown_owner();
        } else {
            live_lock_release();
        }
        return true;
    }
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
#if XIAOTAI_FEATURE_LIVE_VIEW
        connect_view_locked(live_snap_locked()->view.generation, ev->generation);
#endif
        live_lock_release();
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED ||
               ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
        if (g_live.view.close == VIEW_OPEN) {
            if (live_snap_locked()->view.state == XIAOTAI_UI_SESSION_ACTIVE &&
                ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED && ev->result == XIAOTAI_OK) {
                /* Genuine normal exit from an ACTIVE live view: reset backoff and
                 * rebuild passive view listen immediately. */
                g_live.view.passive_retry_count = 0U;
                g_live.view.backoff_on_drain = false;
            } else if (g_live.view.media_lease.active &&
                       live_snap_locked()->view.state != XIAOTAI_UI_SESSION_ACTIVE) {
                /* Promoted passive view ended before reaching ACTIVE: arm bounded
                 * backoff so repeated instant disconnects cannot spin at 0 ms. */
                g_live.view.backoff_on_drain = true;
                g_live.view.passive_last_err = ev->result;
            }
        }
        live_lock_release();
        live_sess_begin_view_teardown_owner();
    } else {
        live_lock_release();
    }
    return true;
}
#endif

#if XIAOTAI_FEATURE_LIVE_VIEW
void live_sess_view_talkback_stop_action_owner(uint64_t generation)
{
    bool match = false;
    live_lock_acquire();
    if (live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE &&
        g_live.view.close == VIEW_OPEN &&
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
#endif
