// SPDX-License-Identifier: MIT
#include "live_session_internal.h"

#include "xiaotai/port/log.h"

void live_sess_cancel_rtc_drain_timer_locked(void)
{
    if (g_live.drain_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.drain_timer_id);
        g_live.drain_timer_id = 0U;
    }
    g_live.drain_timer_gen = 0U;
}

static void on_rtc_drain_retry_timeout(void *ctx);

/* ------------------------------------------- shared media / pump / RTC */

live_audio_gate_t g_live_audio_gate;

/* Terminal transitions only. Hold before publishing or waiting for
 * control traffic. This takes no media loan and runs no callbacks.
 * A repeated hold or a closed generation already rejects audio. The pump
 * retires the ticket on stop, so there is deliberately no resume. */
void live_sess_hold_final_audio_locked(uint64_t generation)
{
    uint64_t ticket;
    if (generation && g_live_audio_gate.hold) (void)g_live_audio_gate.hold(generation, &ticket);
}

xiaotai_err_t live_sess_stop_pump_if_running(uint64_t generation)
{
    xiaotai_err_t (*installed_stop)(uint64_t) = NULL;
    xiaotai_live_pump_stop_fn legacy_stop = NULL;
    void *ctx = NULL;
    bool should_stop = false;

    live_lock_acquire();
    if ((g_live.pump_gen != 0U) && g_live.pump_gen == generation) {
        g_live.pump_gen = 0U;
        installed_stop = g_live.pump_ops.stop;
        legacy_stop = g_live.assembly.pump_stop;
        ctx = g_live.assembly.pump_ctx;
        should_stop = true;
    }
    live_lock_release();

    if (!should_stop) return XIAOTAI_OK;
    live_diag_count_pump_stop();
    if (installed_stop) return installed_stop(generation);
    return legacy_stop ? legacy_stop(generation, ctx) : XIAOTAI_OK;
}

xiaotai_err_t live_sess_start_pump_for_gen(uint64_t generation, uint8_t audio_stream, uint8_t video_stream)
{
    xiaotai_err_t (*installed_start)(uint64_t, uint8_t, uint8_t) = NULL;
    xiaotai_live_pump_start_fn legacy_start = NULL;
    void *ctx = NULL;
    live_lock_acquire();
    const bool required = g_sess.view_starting == generation;
    installed_start = g_live.pump_ops.start;
    legacy_start = g_live.assembly.pump_start;
    ctx = g_live.assembly.pump_ctx;
    live_lock_release();

    if (!installed_start && !legacy_start) return required ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_OK;
    const xiaotai_err_t err = installed_start ? installed_start(generation, audio_stream, video_stream)
                                              : legacy_start(generation, video_stream != LIVE_VIDEO_STREAM_NONE, ctx);
    if (err == XIAOTAI_OK) {
        live_lock_acquire();
        g_live.pump_gen = generation;
        live_lock_release();
        live_diag_count_pump_start();
    }
    return err;
}

xiaotai_err_t live_sess_stop_cloud_rtc(uint64_t generation)
{
    xiaotai_cloud_service_session *s = NULL;
    xiaotai_err_t (*rtc_start)(xiaotai_cloud_service_session *, xiaotai_cloud_service_rtc_mode, uint64_t) = NULL;
    live_lock_acquire();
    if (g_live.has_cloud_ops && g_live.cloud_session && g_live.cloud_ops.rtc_start) {
        s = g_live.cloud_session;
        rtc_start = g_live.cloud_ops.rtc_start;
    }
    live_lock_release();
    if (!rtc_start || generation == 0U) return XIAOTAI_OK;
    return rtc_start(s, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, generation);
}

xiaotai_media_status_t live_sess_stop_media_for_gen(uint64_t generation)
{
    bool started = false;
    xiaotai_media_status_t (*stop)(uint64_t, uint32_t) = NULL;
    live_lock_acquire();
    if ((g_live.media_gen != 0U) && g_live.media_gen == generation) {
        g_live.media_gen = 0U;
#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
        live_publish_locked(); /* The displayed generation changed, even on a same-call rebind. */
#endif
        started = true;
    }
    stop = live_media_ops()->stop;
    live_lock_release();
    if (!started || !stop || generation == 0U) return XIAOTAI_MEDIA_OK;
    live_ring_stop_owner();
    const xiaotai_media_status_t rc = stop(generation, 0U);
    live_ring_start_owner();
    return rc;
}

/* ------------------------------------------- drain retry & activity mgmt */

/* An explicit denial belongs to the login that issued the request. Keep
 * the terminal result until the owner queue accepts it, including on OOM. */
static void flush_revocation(void)
{
    live_lock_acquire();
    const uint64_t online = g_live_variant.revoked_login;
    live_lock_release();
    if (!online) return;
    const xiaotai_err_t err = xiaotai_on_owner()
        ? xiaotai_event_emit_owner_terminal("live.login.revoked", NULL, &online, sizeof online)
        : xiaotai_event_emit("live.login.revoked", NULL, &online, sizeof online);
    if (err) {
        live_sess_request_drain_retry();
        return;
    }
    live_lock_acquire();
    if (g_live_variant.revoked_login == online) g_live_variant.revoked_login = 0;
    live_lock_release();
}

void live_report_revocation(uint64_t online)
{
    live_lock_acquire();
    if (online && online == g_live_variant.login && !g_live.ai.io_stopping)
        g_live_variant.revoked_login = online;
    live_lock_release();
    flush_revocation();
}

static bool has_pending_drain_locked(void)
{
    return g_live_variant.revoked_login ||
           g_live.draining_rtc_gen != 0U || live_sess_has_waiting_locked() || live_sess_has_pending_room_drain_locked() || live_sess_has_busy_step_locked() ||
           live_sess_has_pending_view_io_locked() ||
           g_live.ai.failure != AI_FAIL_NONE || g_live.ai.transfer == AI_REPLY || ai_result_pending(g_live.ai.reply) ||
           g_live.ai.target != AI_EMPTY ||
           g_live.call.access_retry_gen != 0U || g_live.call.lease_retry ||
           g_live.view.reconcile_needed ||
           (g_live.sys_pending != SYS_IDLE && !g_live.call.notice_running[LIVE_NOTICE_REJECT]) ||
           g_sess.cancel_pending.attempt ||
           (!g_live.call.notice_running[LIVE_NOTICE_REJECT] && live_sess_has_voip_rejection_locked());
}

void live_sess_cancel_rtc_drain_timer_if_idle_locked(void)
{
    if (!has_pending_drain_locked()) {
        live_sess_cancel_rtc_drain_timer_locked();
    }
}

/* Independent owner-serialized cloud drain retry timer (zero heap, no 2s cap).
 * Ensures pending room LEFT/leave and old RTC IDLE that hit BUSINESS contention
 * drain automatically once BUSINESS is released, even with no AI worker alive. */
void live_sess_arm_drain_retry_owner(void)
{
    if (!xiaotai_framework_active() || !xiaotai_on_owner()) return;

    uint64_t seq = 0U;
    live_lock_acquire();
    const bool need_arm = !g_live.ai.io_stopping &&
                          has_pending_drain_locked() &&
                          g_live.drain_timer_id == 0U;
    if (need_arm) {
        seq = ++g_live.drain_timer_seq;
        if (seq == 0U) seq = ++g_live.drain_timer_seq;
    }
    live_lock_release();
    if (!seq) return; /* Only an armed request receives a nonzero sequence. */

    uint32_t tid = 0U;
    const xiaotai_err_t terr = xiaotai_timer_start(
        LIVE_RTC_DRAIN_RETRY_MS, on_rtc_drain_retry_timeout, (void *)(uintptr_t)(uint32_t)seq, &tid);
    if (terr != XIAOTAI_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "rtc drain retry timer start failed: err=%d", (int)terr);
        return;
    }

    bool kept = false;
    live_lock_acquire();
    if (!g_live.ai.io_stopping && has_pending_drain_locked() && g_live.drain_timer_id == 0U) {
        g_live.drain_timer_id = tid;
        g_live.drain_timer_gen = seq;
        kept = true;
    }
    live_lock_release();
    if (!kept) {
        xiaotai_timer_cancel(tid);
    }
}

void live_sess_arm_rtc_drain_retry_owner(uint64_t rtc_gen)
{
    (void)rtc_gen;
    live_sess_arm_drain_retry_owner();
}

static void owner_arm_rtc_drain_job(void *ctx)
{
    (void)ctx;
    live_sess_arm_drain_retry_owner();
}

static bool need_drain_timer_locked(const live_ai_io_op_t *unused)
{
    (void)unused;
    return !g_live.ai.io_stopping && !g_live.drain_timer_id && has_pending_drain_locked();
}

void live_sess_request_drain_retry(void)
{
    if (!xiaotai_framework_active()) return;
    if (xiaotai_on_owner()) {
        live_sess_arm_drain_retry_owner();
        return;
    }
    (void)live_sess_post_until(owner_arm_rtc_drain_job, NULL, xiaotai_time_us() + 500000LL,
                               need_drain_timer_locked, NULL);
}

void live_sess_request_rtc_drain_retry(uint64_t rtc_gen)
{
    if (rtc_gen == 0U) return;
    live_sess_request_drain_retry();
}

bool live_sess_answer_handover_ready_locked(void)
{
    const live_call_domain_t *call = &g_live.call;
    return call->handover_gen != 0U && !call->handover_defer &&
           call->lease.active && call->lease.granted &&
           live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING &&
           call->handover_gen == live_snap_locked()->call.generation;
}

static void run_pending_drain_owner(void)
{
    uint64_t drain_gen = 0U;
    /* Snapshot the work due at entry. Owner callbacks can schedule more work
     * while the lock is released. Leave those requests for the next pass. */
    enum {
        DRAIN_ROOM = 1U, DRAIN_CANCEL = 2U, DRAIN_REJECT = 4U, DRAIN_VIEW = 8U,
        DRAIN_ACCESS = 16U, DRAIN_ANSWER = 32U, DRAIN_SYSTEM = 64U, DRAIN_BUSY = 128U,
        RELEASE_FG = 256U, RELEASE_CALL = 512U, FINISH_VIEW = 1024U, RUN_AI = 2048U,
    };
    unsigned due = 0;
    bool has_ai_handoff = false;

    live_lock_acquire();
    /* Never clear draining_rtc_gen merely because a newer fg_rtc_gen/call_rtc_gen
     * was allocated before actually taking over the RTC slot; only clear once
     * RTC_IDLE succeeds/reports INVALID_STATE, RTC_CLOSED arrives, or a newer
     * rtc_start(DIAL/LISTEN) succeeds via live_sess_clear_older_draining_locked(). */
    if (!g_live.ai.io_stopping && has_pending_drain_locked()) {
        drain_gen = g_live.draining_rtc_gen;
        if (live_sess_has_pending_room_drain_locked()) due |= DRAIN_ROOM;
        if (g_sess.cancel_pending.attempt != 0) due |= DRAIN_CANCEL;
        if (!g_live.call.notice_running[LIVE_NOTICE_REJECT] && live_sess_has_voip_rejection_locked()) due |= DRAIN_REJECT;
        if (live_sess_has_pending_view_io_locked()) due |= DRAIN_VIEW;
        has_ai_handoff = g_live.ai.transfer == AI_REPLY || ai_result_pending(g_live.ai.reply) ||
                         g_live.ai.target != AI_EMPTY;
        if (g_live.call.access_retry_gen != 0U) due |= DRAIN_ACCESS;
        if (g_live.call.lease_retry) due |= DRAIN_ANSWER;
        if (g_live.sys_pending != SYS_IDLE) due |= DRAIN_SYSTEM;
        if (live_sess_has_busy_step_locked()) due |= DRAIN_BUSY;
        if (drain_gen || due) ++g_sess.view_depth;
    }
    live_lock_release();

    if (!drain_gen && !due) {
        if (has_ai_handoff) {
            live_sess_arm_drain_retry_owner();
        }
        return;
    }
    if (due & DRAIN_REJECT) (void)live_sess_flush_voip_rejections();
    if (due & DRAIN_CANCEL) (void)live_sess_flush_voip_cancel();

    if (due & DRAIN_ROOM) {
        (void)live_sess_flush_pending_room_drain();
    }

    xiaotai_err_t rtc_err = XIAOTAI_OK;
    if (drain_gen != 0U) {
        live_lock_acquire();
        const bool end_stop_inflight = !g_live.ai.io_stopping && g_live.ai.end_stop_rtc_gen == drain_gen;
        live_lock_release();
        rtc_err = end_stop_inflight ? XIAOTAI_ERR_BUSY : live_sess_stop_cloud_rtc(drain_gen);
    }
    bool complete_handover = false;
    live_ai_handoff_t ai_handoff = {0};
    uint64_t hgen = 0U;
    bool reschedule = false;

    live_lock_acquire();
    if (drain_gen != 0U && g_live.draining_rtc_gen == drain_gen) {
        if (rtc_err == XIAOTAI_OK) {
            g_live.draining_rtc_gen = 0U;
            if (g_live.ai.cancel_drain_rtc_gen == drain_gen) g_live.ai.cancel_drain_rtc_gen = 0U;
            if (g_live.view.close == VIEW_DRAINING && g_live.fg_rtc_gen == drain_gen) {
                due |= FINISH_VIEW;
            } else {
                if (g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == drain_gen) {
                    due |= RELEASE_FG;
                }
                if (g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == drain_gen) {
                    due |= RELEASE_CALL;
                }
                if (!g_live.ai.io_stopping && live_sess_answer_handover_ready_locked()) {
                    /* Incoming answer preemption always takes priority over any stale AI handoff. */
                    live_sess_clear_ai_handoff_locked();
                    complete_handover = true;
                    hgen = g_live.call.handover_gen;
                } else if (!g_live.ai.io_stopping && g_live.ai.transfer == AI_DRAIN &&
                           g_live.ai.handoff.rtc_gen == drain_gen) {
                    if (g_live.call.handover_gen != 0U || live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE ||
                        !g_live.cloud_online || g_live.online_gen != g_live.ai.handoff.online_gen) {
                        live_sess_clear_ai_handoff_locked();
                    } else {
                        ai_handoff = g_live.ai.handoff;
                        due |= RUN_AI;
                        live_sess_clear_ai_handoff_locked();
                    }
                }
            }
        } else if (rtc_err != XIAOTAI_ERR_BUSY) {
            g_live.draining_rtc_gen = 0U;
            if (g_live.ai.cancel_drain_rtc_gen == drain_gen) g_live.ai.cancel_drain_rtc_gen = 0U;
            if (g_live.view.close == VIEW_DRAINING && g_live.fg_rtc_gen == drain_gen) {
                due |= FINISH_VIEW;
            } else {
                if (g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == drain_gen) {
                    due |= RELEASE_FG;
                }
                if (g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == drain_gen) {
                    due |= RELEASE_CALL;
                }
                if (g_live.call.handover_gen != 0U) {
                    live_sess_clear_ai_handoff_locked();
                    if (rtc_err == XIAOTAI_ERR_INVALID_STATE && !g_live.ai.io_stopping &&
                        live_sess_answer_handover_ready_locked()) {
                        complete_handover = true;
                        hgen = g_live.call.handover_gen;
                    } else if (rtc_err != XIAOTAI_ERR_INVALID_STATE) {
                        g_live.call.handover_drain_err = rtc_err;
                    }
                } else if (g_live.ai.transfer == AI_DRAIN && g_live.ai.handoff.rtc_gen == drain_gen) {
                    if (!g_live.ai.io_stopping && rtc_err == XIAOTAI_ERR_INVALID_STATE &&
                        live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE &&
                        g_live.cloud_online && g_live.online_gen == g_live.ai.handoff.online_gen) {
                        ai_handoff = g_live.ai.handoff;
                        due |= RUN_AI;
                    }
                    live_sess_clear_ai_handoff_locked();
                }
            }
        }
    }
    live_sess_cancel_rtc_drain_timer_if_idle_locked();
    live_lock_release();

    if (due & FINISH_VIEW) {
        live_sess_complete_view_drain_owner(drain_gen, rtc_err);
    }
    if (due & RELEASE_FG) {
        live_sess_lease_release_owner(&g_live.fg_lease);
    }
    if (due & RELEASE_CALL) {
        live_sess_lease_release_owner(&g_live.call.lease);
    }
    if (due & (DRAIN_ANSWER | RELEASE_FG)) {
        live_sess_retry_answer_lease_owner();
    }
    if (due & DRAIN_ACCESS) {
        live_sess_retry_voip_access_owner();
    }
    if (due & DRAIN_BUSY) {
        live_sess_run_busy_steps_owner();
    }
    /* Execute AI handoff target while STILL holding g_sess.view_depth so concurrent
     * xiaotai_live_reset() cannot tear down cs before async handoff starts! */
    if (due & RUN_AI) {
        live_sess_execute_ai_handoff_target_owner(&ai_handoff);
        xiaotai_live_wipe(&ai_handoff, sizeof ai_handoff);
    }
    if (due & DRAIN_SYSTEM) {
        live_sess_try_complete_pending_system_action_owner();
    }
    live_lock_acquire();
    live_sess_cancel_rtc_drain_timer_if_idle_locked();
    reschedule = !g_live.ai.io_stopping && has_pending_drain_locked();
    live_sess_leave_view_locked();
    live_lock_release();

    if (complete_handover && hgen != 0U) {
        live_session_on_handover_complete(hgen, XIAOTAI_OK);
    }
    if (reschedule) {
        live_sess_arm_drain_retry_owner();
    }
}

static void owner_run_drain_job(void *ctx)
{
    (void)ctx;
    live_sess_flush_pending_ai_handoff_owner();
    live_sess_flush_pending_ai_handoff_target_owner();
    run_pending_drain_owner();
    live_sess_run_waiting_owner();
}

void live_sess_post_wire_drain_if_needed(void)
{
    live_lock_acquire();
    const bool need_drain = !g_live.ai.io_stopping && has_pending_drain_locked();
    live_lock_release();
    if (need_drain && xiaotai_run(owner_run_drain_job, NULL) != XIAOTAI_OK) {
        live_sess_request_drain_retry();
    }
}

static void on_rtc_drain_retry_timeout(void *ctx)
{
    live_sess_flush_pending_ai_fail_owner();
    live_sess_ai_post_handoff_done_job_owner();
    live_sess_ai_post_handoff_target_done_job_owner();
    live_sess_flush_pending_view_io_owner();
    const uint32_t expected_lo = (uint32_t)(uintptr_t)ctx;
    bool matched = false;
    bool need_passive_reconcile = false;

    live_lock_acquire();
    if (g_live.drain_timer_id != 0U && (uint32_t)g_live.drain_timer_gen == expected_lo) {
        g_live.drain_timer_id = 0U;
        g_live.drain_timer_gen = 0U;
        need_passive_reconcile = !g_live.ai.io_stopping && g_live.view.reconcile_needed;
        matched = !g_live.ai.io_stopping && has_pending_drain_locked();
    }
    live_lock_release();

    if (need_passive_reconcile) {
        live_sess_reconcile_passive_view_owner();
    }
    if (matched) {
        flush_revocation();
        run_pending_drain_owner();
        live_sess_run_waiting_owner();
    }
}

/* Re-verify a previously BUSY draining RTC generation per cloud_service.h:354-360
 * so a single dropped RTC_CLOSED event never permanently wedges future answers.
 * Clears draining_rtc_gen ONLY when IDLE returns XIAOTAI_OK (truly drained);
 * keeps draining_rtc_gen intact when still XIAOTAI_ERR_BUSY. */
xiaotai_err_t live_sess_recheck_draining_rtc_owner(void)
{
    uint64_t drain_gen = 0U;
    bool end_stop_inflight = false;
    live_lock_acquire();
    drain_gen = g_live.draining_rtc_gen;
    end_stop_inflight = drain_gen != 0U && !g_live.ai.io_stopping && g_live.ai.end_stop_rtc_gen == drain_gen;
    live_lock_release();
    if (drain_gen == 0U) return XIAOTAI_OK;
    if (end_stop_inflight) {
        live_sess_arm_drain_retry_owner();
        return XIAOTAI_ERR_BUSY;
    }

    const xiaotai_err_t err = live_sess_stop_cloud_rtc(drain_gen);
    if (err == XIAOTAI_OK) {
        bool finish_view = false;
        bool release_fg = false;
        bool release_call = false;
        live_lock_acquire();
        if (g_live.draining_rtc_gen == drain_gen) {
            g_live.draining_rtc_gen = 0U;
            if (g_live.ai.transfer == AI_DRAIN && g_live.ai.handoff.rtc_gen == drain_gen) {
                live_sess_clear_ai_handoff_locked();
            }
            if (xiaotai_on_owner()) live_sess_cancel_rtc_drain_timer_if_idle_locked();
            finish_view = g_live.view.close == VIEW_DRAINING && g_live.fg_rtc_gen == drain_gen;
            if (!finish_view) {
                release_fg = g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == drain_gen;
                release_call = g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == drain_gen;
            }
        }
        live_lock_release();
        if (finish_view && xiaotai_on_owner()) {
            live_sess_complete_view_drain_owner(drain_gen, XIAOTAI_OK);
        }
        if (release_fg && xiaotai_on_owner()) {
            live_sess_lease_release_owner(&g_live.fg_lease);
        }
        if (release_call && xiaotai_on_owner()) {
            live_sess_lease_release_owner(&g_live.call.lease);
        }
    } else if (err == XIAOTAI_ERR_BUSY) {
        live_sess_arm_drain_retry_owner();
    } else {
        bool finish_view = false;
        bool release_fg = false;
        bool release_call = false;
        live_lock_acquire();
        if (g_live.draining_rtc_gen == drain_gen) {
            g_live.draining_rtc_gen = 0U;
            if (g_live.ai.transfer == AI_DRAIN && g_live.ai.handoff.rtc_gen == drain_gen) {
                live_sess_clear_ai_handoff_locked();
            }
            if (xiaotai_on_owner()) live_sess_cancel_rtc_drain_timer_if_idle_locked();
            if (g_live.view.close == VIEW_DRAINING && g_live.fg_rtc_gen == drain_gen) {
                finish_view = true;
            } else {
                release_fg = g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == drain_gen;
                release_call = g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == drain_gen;
            }
        }
        live_lock_release();
        if (finish_view && xiaotai_on_owner()) {
            live_sess_complete_view_drain_owner(drain_gen, err);
        }
        if (release_fg && xiaotai_on_owner()) {
            live_sess_lease_release_owner(&g_live.fg_lease);
        }
        if (release_call && xiaotai_on_owner()) {
            live_sess_lease_release_owner(&g_live.call.lease);
        }
    }
    return err;
}

void live_sess_clear_older_draining_locked(uint64_t started_rtc_gen)
{
    if (g_live.draining_rtc_gen != 0U && g_live.draining_rtc_gen < started_rtc_gen) {
        g_live.draining_rtc_gen = 0U;
        if (xiaotai_on_owner()) {
            live_sess_cancel_rtc_drain_timer_if_idle_locked();
        }
    }
}

/* ------------------------------------------- serialized async I/O worker */

/* Re-issue real RTC_IDLE drain from ai_io_worker after BUSINESS is released so
 * a hangup/cancel during rtc_subscribe_audio or rtc_send_command never leaves
 * the old RTC occupying the cloud_rtc slot. */
void live_sess_drain_cancelled_rtc_worker(xiaotai_cloud_service_session *cs, const xiaotai_live_cloud_ops_t *cops,
                                          uint64_t rtc_gen)
{
    if (!cs || !cops || !cops->rtc_start || rtc_gen == 0U) return;
    const int64_t deadline = xiaotai_time_us() + 2000000LL;
    bool timer_requested = false;
    for (;;) {
        const xiaotai_err_t rtc_err = cops->rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, rtc_gen);
        bool complete_handover = false;
        bool post_owner_drain = false;
        uint64_t hgen = 0U;
        bool stop_retry = false;
        bool arm_early = false;

        live_lock_acquire();
        if (rtc_err == XIAOTAI_OK) {
            if (g_live.ai.cancel_drain_rtc_gen == rtc_gen) g_live.ai.cancel_drain_rtc_gen = 0U;
            const bool owner_handoff_needed =
                (g_live.view.close == VIEW_DRAINING && g_live.fg_rtc_gen == rtc_gen) ||
                (g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == rtc_gen) ||
                (g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == rtc_gen) ||
                (g_live.ai.transfer == AI_DRAIN && g_live.ai.handoff.rtc_gen == rtc_gen);
            if (owner_handoff_needed) {
                if (g_live.draining_rtc_gen == 0U) g_live.draining_rtc_gen = rtc_gen;
                post_owner_drain = !g_live.ai.io_stopping;
            } else if (g_live.draining_rtc_gen == rtc_gen) {
                g_live.draining_rtc_gen = 0U;
                complete_handover = live_sess_answer_handover_ready_locked();
                hgen = g_live.call.handover_gen;
            }
            stop_retry = true;
        } else if (rtc_err != XIAOTAI_ERR_BUSY) {
            if (g_live.ai.cancel_drain_rtc_gen == rtc_gen) g_live.ai.cancel_drain_rtc_gen = 0U;
            const bool owner_handoff_needed =
                (g_live.view.close == VIEW_DRAINING && g_live.fg_rtc_gen == rtc_gen) ||
                (g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == rtc_gen) ||
                (g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == rtc_gen) ||
                (g_live.ai.transfer == AI_DRAIN && g_live.ai.handoff.rtc_gen == rtc_gen);
            if (owner_handoff_needed) {
                if (g_live.draining_rtc_gen == 0U) g_live.draining_rtc_gen = rtc_gen;
                post_owner_drain = !g_live.ai.io_stopping;
            } else if (g_live.draining_rtc_gen == rtc_gen) {
                g_live.draining_rtc_gen = 0U;
            }
            if (g_live.call.handover_gen != 0U && rtc_err != XIAOTAI_ERR_INVALID_STATE) {
                g_live.call.handover_drain_err = rtc_err;
            }
            stop_retry = true;
        } else {
            if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < rtc_gen) {
                g_live.draining_rtc_gen = rtc_gen;
                g_live.call.handover_drain_err = XIAOTAI_OK;
            }
            arm_early = !timer_requested && !g_live.ai.io_stopping && g_live.draining_rtc_gen == rtc_gen &&
                        g_live.drain_timer_id == 0U;
            stop_retry = g_live.ai.io_stopping || (g_live.draining_rtc_gen != rtc_gen);
        }
        live_lock_release();

        if (post_owner_drain) {
            live_sess_post_wire_drain_if_needed();
        } else if (complete_handover && hgen != 0U) {
            (void)xiaotai_live_complete_handover(hgen, XIAOTAI_OK);
        }
        if (stop_retry) return;
        if (arm_early) {
            timer_requested = true;
            live_sess_request_rtc_drain_retry(rtc_gen);
        }
        if (!live_sess_wait_progress(deadline, 20U)) {
            /* Re-verify owner drain timer is armed before exiting worker. */
            live_sess_request_rtc_drain_retry(rtc_gen);
            return;
        }
    }
}

void live_sess_post_op_drain_if_needed(xiaotai_cloud_service_session *cs, const xiaotai_live_cloud_ops_t *cops,
                                       uint64_t op_rtc_gen)
{
    uint64_t drain_gen = 0U;
    live_lock_acquire();
    if (!g_live.ai.io_stopping && g_live.ai.cancel_drain_rtc_gen != 0U &&
        (op_rtc_gen == 0U || g_live.ai.cancel_drain_rtc_gen <= op_rtc_gen)) {
        drain_gen = g_live.ai.cancel_drain_rtc_gen;
        g_live.ai.cancel_drain_rtc_gen = 0U;
        if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < drain_gen) {
            g_live.draining_rtc_gen = drain_gen;
        }
    }
    live_lock_release();
    if (drain_gen != 0U) {
        live_sess_drain_cancelled_rtc_worker(cs, cops, drain_gen);
    }
}
