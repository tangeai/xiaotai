// SPDX-License-Identifier: MIT
/* live_view and H5 stream-14 downlink talkback domain for core/desk live session. */
#include "live_session_internal.h"

#include "xiaotai/port/log.h"

bool live_sess_has_pending_view_io_locked(void)
{
    return g_live.view_sub_done_pending || g_live.view_unsub_done_pending ||
           g_live.view_subscribing || g_live.view_unsubscribing;
}

static bool view_connecting_locked(uint64_t biz_gen, uint64_t rtc_gen)
{
    return g_live.snap.view.state == XIAOTAI_UI_SESSION_CONNECTING &&
           g_live.snap.view.generation == biz_gen && g_live.fg_rtc_gen == rtc_gen &&
           !g_live.view_closing && !g_live.view_waiting_drain &&
           g_live.fg_activity_id != 0U;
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
                           g_live.snap.view.state == XIAOTAI_UI_SESSION_CONNECTING;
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
                                     g_live.snap.view.state != XIAOTAI_UI_SESSION_CONNECTING);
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

/* Step ⑤ of strict live_view teardown: release activity lease LAST after
 * unsub_14 -> pump_stop -> media_stop -> rtc_idle have all completed, then
 * hand off to any waiting higher-priority preemptor. */
void live_sess_complete_view_drain_owner(uint64_t rtc_gen, xiaotai_err_t drain_err)
{
    uint64_t answer_gen = 0U;
    bool has_preempt = false;
    xiaotai_ui_request_t preempt_req = {0};
    bool preempt_ext = false;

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
    g_live.view_audio_playback = false;
    g_live.view_audio_subscribed = false;
    g_live.view_subscribing = false;
    g_live.view_unsubscribing = false;
    g_live.view_closing = false;
    g_live.view_waiting_drain = false;
    g_live.view_sub_done_pending = false;
    g_live.view_sub_done_rtc_gen = 0U;
    g_live.view_unsub_done_pending = false;
    g_live.view_unsub_done_rtc_gen = 0U;
    g_live.view_teardown_has_diag = false;
    g_live.snap.view.state = XIAOTAI_UI_SESSION_IDLE;
    g_live.snap.view.elapsed_s = 0U;
    g_live.snap.view_video = 0U;
    g_live.view_start_us = 0;
    live_sess_end_fg_activity_locked();
    live_publish_locked();

    if (!g_live.ai_io_stopping) {
        answer_gen = g_live.view_answer_handover_gen;
        g_live.view_answer_handover_gen = 0U;
        if (answer_gen == 0U && g_live.view_preempt_pending) {
            has_preempt = true;
            preempt_req = g_live.view_preempt_req;
            preempt_ext = g_live.view_preempt_external;
        }
        g_live.view_preempt_pending = false;
    } else {
        g_live.view_answer_handover_gen = 0U;
        g_live.view_preempt_pending = false;
    }
    live_lock_release();

    if (answer_gen != 0U) {
        live_sess_continue_answer_after_view_owner(answer_gen, drain_err);
    } else if (has_preempt) {
        live_sess_dispatch_request_impl(&preempt_req, preempt_ext);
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
    const bool open = g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_closing;
    if (!open || (g_live.view_waiting_drain && !g_live.ai_io_stopping)) {
        live_lock_release();
        return;
    }
    g_live.view_waiting_drain = false;
    rtc_gen = g_live.fg_rtc_gen;
    rtc_started = g_live.fg_rtc_started ||
                  (g_live.ai_io_stopping && g_live.draining_rtc_gen == rtc_gen && rtc_gen != 0U);
    biz_gen = g_live.snap.view.generation;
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
    const bool open = g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
                      g_live.view_closing || g_live.view_waiting_drain;
    if (!open) {
        live_lock_release();
        return;
    }
    const bool was_closing = g_live.view_closing;
    g_live.view_closing = true;
    if (!was_closing && !g_live.ai_io_stopping) {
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

    /* Step ①: Unsubscribe stream 14 off-owner (never block owner thread). */
    const bool need_unsub = g_live.view_audio_subscribed && g_live.fg_rtc_gen != 0U &&
                            g_live.has_cloud_ops && g_live.cloud_session != NULL &&
                            g_live.cloud_ops.rtc_subscribe_audio != NULL;
    if (need_unsub) {
        if (!g_live.ai_io_stopping) {
            g_live.view_unsubscribing = true;
            live_ai_io_op_t op = {
                .kind = LIVE_VIEW_UNSUBSCRIBE,
                .biz_gen = g_live.snap.view.generation,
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
                biz_gen = g_live.snap.view.generation;
                closing = g_live.view_closing || g_live.snap.view.state != XIAOTAI_UI_SESSION_CONNECTING;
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
            }
            live_lock_release();
            live_sess_begin_view_teardown_owner();
            continue;
        }

        /* Stream 14 is now subscribed; start pump ONLY now (zero stream-10 misplay window). */
        live_lock_acquire();
        if (g_live.fg_rtc_gen != rtc_gen || g_live.view_closing || g_live.ai_io_stopping) {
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

        live_lock_acquire();
        g_sess.view_starting = 0U;
        if (pump_err == XIAOTAI_OK && !g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
            g_live.snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
            g_live.view_start_us = xiaotai_time_us();
            live_publish_locked();
            live_lock_release();
            continue;
        }
        if (pump_err != XIAOTAI_OK) {
            record_view_diag_locked(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_OK, pump_err);
        }
        live_lock_release();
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
        status = media.prepare_profile(rtc_gen, &config, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_LIVE);
    }

    const bool prepared = status == XIAOTAI_MEDIA_OK;
    live_lock_acquire();
    if (prepared && g_live.fg_rtc_gen == rtc_gen) {
        g_live.media_started = true;
        g_live.media_gen = rtc_gen;
        if (!g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
            live_lock_release();
            status = media.start(rtc_gen);
            live_lock_acquire();
        }
    }

    if (status == XIAOTAI_MEDIA_OK && !g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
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
                live_lock_release();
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
    if (status == XIAOTAI_MEDIA_OK && !g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
        g_live.snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
        g_live.view_start_us = xiaotai_time_us();
        live_publish_locked();
    } else {
        if (status != XIAOTAI_MEDIA_OK || pump_err != XIAOTAI_OK) {
            record_view_diag_locked(biz_gen, status, XIAOTAI_OK, pump_err);
        }
        live_lock_release();
        live_sess_begin_view_teardown_owner();
        live_lock_acquire();
    }
    live_sess_leave_view_locked();
}

void live_sess_start_view_owner(void)
{
    live_lock_acquire();
    if (!g_live.registered || g_live.ai_io_stopping || g_live.system_resetting || g_sess.view_depth ||
        g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.view_closing || g_live.view_waiting_drain ||
        g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
        (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE && g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        return;
    }
    ++g_sess.view_depth;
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
        g_live.snap.view.generation = gen;
        live_publish_locked();
        live_lock_release();
        live_diag_record_media_failure(gen, XIAOTAI_MEDIA_UNSUPPORTED, XIAOTAI_MEDIA_OK, XIAOTAI_OK, XIAOTAI_OK);
        goto done;
    }
    const xiaotai_activity_t act = {
        .name = "view",
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_LINK |
                     (want_playback ? XIAOTAI_RESOURCE_AUDIO_OUT : 0U),
        .revoked = live_sess_on_fg_activity_revoked,
        .ctx = NULL,
        .generation = (uint32_t)gen,
    };
    uint32_t act_id = 0U;
    if (xiaotai_activity_begin(&act, &act_id) != XIAOTAI_OK) goto done;

    live_lock_acquire();
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_activity_id = act_id;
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
    g_live.view_preempt_pending = false;
    g_live.snap.view.generation = gen;
    g_live.snap.view.state = XIAOTAI_UI_SESSION_CONNECTING;
    g_live.snap.view_video = 1U;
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
            g_live.snap.view.state = XIAOTAI_UI_SESSION_IDLE;
            g_live.snap.view_video = 0U;
            live_sess_end_fg_activity_locked();
            live_publish_locked();
            live_lock_release();
        }
    }
done:
    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
}

/* Priority table aligned with ③ arbitration: call=10 > ai=5 > room=4 > view=3. */
static uint8_t view_preempt_priority(uint8_t action)
{
    switch (action) {
    case XIAOTAI_UI_DIAL:
    case XIAOTAI_UI_VIDEO_DIAL:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        return 10U;
    case XIAOTAI_UI_AI_START:
        return 5U;
    case XIAOTAI_UI_ROOM_JOIN:
    case XIAOTAI_UI_ROOM_JOIN_INVITE:
    case XIAOTAI_UI_ROOM_JOIN_ASSIGNED:
        return 4U;
    default:
        return 0U;
    }
}

bool live_sess_try_preempt_view_owner(const xiaotai_ui_request_t *req, bool external)
{
    const uint8_t prio = req ? view_preempt_priority(req->action) : 0U;
    if (prio == 0U) return false;

    const bool is_dial = prio == 10U;
    const bool wechat = req->action == XIAOTAI_UI_WECHAT_AUDIO_DIAL || req->action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;

    live_lock_acquire();
    const bool view_open = g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
                           g_live.view_closing || g_live.view_waiting_drain;
    const bool non_view_busy = g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
                               g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
                               (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE &&
                                g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING);
    if (!view_open || non_view_busy || g_live.ai_io_stopping || g_live.system_resetting) {
        live_lock_release();
        return false;
    }
    if (is_dial) {
        if (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE ||
            g_live.snap.contacts_generation == 0U ||
            req->generation != g_live.snap.contacts_generation ||
            (!wechat && req->value >= g_live.snap.device_count)) {
            live_lock_release();
            return false;
        }
        if (wechat && !g_live.has_wechat) {
            g_live.guide = g_live.caps.screen_width ? XIAOTAI_UI_WECHAT_SHOW_MINI_PROGRAM
                                                    : XIAOTAI_UI_WECHAT_PROMPT_SCAN_DEVICE;
            live_publish_locked();
            live_lock_release();
            return true;
        }
    }
    if (g_live.view_answer_handover_gen == 0U) {
        if (!g_live.view_preempt_pending || prio >= view_preempt_priority(g_live.view_preempt_req.action)) {
            g_live.view_preempt_pending = true;
            g_live.view_preempt_req = *req;
            g_live.view_preempt_external = external;
        }
    }
    live_lock_release();
    live_sess_begin_view_teardown_owner();
    return true;
}

bool live_sess_view_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!((g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_closing) &&
          g_live.fg_rtc_gen != 0U &&
          g_live.fg_rtc_gen == ev->generation)) {
        return false;
    }
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
        connect_view_locked(g_live.snap.view.generation, ev->generation);
        live_lock_release();
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED ||
               ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
        live_lock_release();
        live_sess_begin_view_teardown_owner();
    } else {
        live_lock_release();
    }
    return true;
}
