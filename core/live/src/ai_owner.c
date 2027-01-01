// SPDX-License-Identifier: MIT
#include "live_session_internal.h"

#include <string.h>

#include "xiaotai/port/log.h"

void live_sess_cancel_ai_connect_timer_locked(void)
{
    if (g_live.ai.connect_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ai.connect_timer_id);
        g_live.ai.connect_timer_id = 0U;
    }
    g_live.ai.connect_timer_gen = 0U;
}

void live_sess_cancel_ai_handshake_timer_locked(void)
{
    if (g_live.ai.handshake_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ai.handshake_timer_id);
        g_live.ai.handshake_timer_id = 0U;
    }
    g_live.ai.handshake_timer_gen = 0U;
}

void live_sess_clear_ai_handoff_locked(void)
{
    const bool draining = g_live.ai.transfer == AI_DRAIN;
    g_live.ai.transfer = AI_FREE;
    g_live.ai.reply = AI_EMPTY;
    g_live.ai.handoff_reply_failed = false;
    g_live.ai.handoff_remote_ended = false;
    g_live.ai.handoff_cancel_biz_gen = 0U;
    g_live.ai.handoff_remote_end_rtc_gen = 0U;
    xiaotai_live_wipe(&g_live.ai.handoff, sizeof g_live.ai.handoff);
    if (draining) live_publish_locked(); /* Reopen dial actions even if the target was cancelled. */
}

void live_sess_clear_ai_handoff_target_locked(void)
{
    live_ai_domain_t *ai = &g_live.ai;
    ai->target = AI_EMPTY;
    ai->handoff_target_kind = LIVE_AI_HANDOFF_NONE;
    ai->handoff_target_biz_gen = 0U;
    ai->handoff_target_rtc_gen = 0U;
    ai->handoff_target_online_gen = 0U;
    ai->handoff_target_err = XIAOTAI_OK;
    ai->handoff_target_stage = NULL;
    ai->handoff_target_pending_room_id[0] = '\0';
    xiaotai_live_wipe(ai->handoff_target_call_room, sizeof ai->handoff_target_call_room);
    xiaotai_live_wipe(&ai->handoff_target_room, sizeof ai->handoff_target_room);
    xiaotai_live_wipe(&ai->handoff_target_access_ref, sizeof ai->handoff_target_access_ref);
}

static void clear_failure_locked(void)
{
    g_live.ai.failure = AI_FAIL_NONE;
    g_live.ai.fail_biz_gen = 0U;
    g_live.ai.fail_rtc_gen = 0U;
    g_live.ai.fail_stage = NULL;
    g_live.ai.fail_err = XIAOTAI_OK;
}

void live_sess_clear_ai_protocol_locked(void)
{
    live_opening_reset_locked();
    live_sess_cancel_ai_connect_timer_locked();
    live_sess_cancel_ai_handshake_timer_locked();
    g_live.ai.role_id[0] = '\0';
    g_live.ai.request_id[0] = '\0';
    (void)ai_step(&g_live.ai.phase, AI_RELEASE);
    live_view_clear_caption_locked();
    g_live.ai.round_started = false;
    g_live.ai.drain_deadline = 0;
    xiaotai_live_wipe(&g_live.ai.interrupt, sizeof g_live.ai.interrupt);
    clear_failure_locked();
    live_view_set_ai_phase_locked(XIAOTAI_UI_AI_IDLE);
    live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
    live_view_set_ai_level_locked(0U);
}

#if XIAOTAI_FEATURE_AI_TALK
static bool ai_start_blocked_locked(bool lease_granted)
{
    if (g_live.ai.io_stopping) return true;
    const xiaotai_ui_snapshot_t *snap = live_snap_locked();
    const bool conflict = lease_granted
        ? snap->view.state != XIAOTAI_UI_SESSION_IDLE || view_is_standby(g_live.view.role) || g_live.view.close != VIEW_OPEN
        : g_live.pending_fg.lease.active || g_live.call.pending_dial.active;
    if (live_sess_ai_offline_locked()) {
        live_view_ai_start_error_locked(XIAOTAI_UI_AI_START_ERROR_OFFLINE);
    } else if (conflict || live_sess_system_busy_locked() || snap->mic_muted ||
               snap->ai.state != XIAOTAI_UI_SESSION_IDLE || snap->room.state != XIAOTAI_UI_SESSION_IDLE ||
               (snap->call.state != XIAOTAI_UI_CALL_IDLE && snap->call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_view_ai_start_error_locked(XIAOTAI_UI_AI_START_ERROR_RESOURCE);
    } else {
        return false;
    }
    return true;
}

static void idle_locked(void)
{
    g_live.fg_rtc_gen = 0U;
    g_live.fg_rtc_started = false;
    live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
    live_view_set_ai_elapsed_s_locked(0U);
    g_live.ai.start_us = 0;
    g_live.fg_has_access = false;
    live_sess_clear_ai_protocol_locked();
}

/* The stop fallback already registered its lease for drain. A failed
 * start instead invalidates any call handover error when RTC is busy. */
static bool stop_and_drain(uint64_t rtc, bool fallback)
{
    const xiaotai_err_t err = live_sess_stop_cloud_rtc(rtc);
    bool hold = false;
    live_lock_acquire();
    if (err == XIAOTAI_ERR_BUSY) {
        g_live.draining_rtc_gen = rtc;
        if (!fallback) g_live.call.handover_drain_err = XIAOTAI_OK;
        if (g_live.fg_lease.active && !g_live.ai.io_stopping) {
            g_live.fg_lease_draining_rtc_gen = rtc;
            hold = true;
        }
    } else {
        if (g_live.draining_rtc_gen == rtc) {
            g_live.draining_rtc_gen = 0U;
            live_sess_cancel_rtc_drain_timer_if_idle_locked();
        }
        if (fallback && g_live.fg_lease_draining_rtc_gen == rtc) g_live.fg_lease_draining_rtc_gen = 0U;
        if (g_live.ai.cancel_drain_rtc_gen == rtc) g_live.ai.cancel_drain_rtc_gen = 0U;
    }
    live_lock_release();
    if (err == XIAOTAI_ERR_BUSY) live_sess_arm_rtc_drain_retry_owner(rtc);
    return hold;
}

static bool reject(const ai_failure_info_t *failure, xiaotai_ui_ai_start_error_t fallback, ai_failure_snapshot_t *out)
{
    const uint64_t rtc = failure->rtc;
    live_lock_acquire();
    const bool match = live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE &&
                       live_snap_locked()->ai.generation == failure->biz && g_live.fg_rtc_gen == rtc;
    if (match) {
        if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
            out->start_error = ai_start_error(failure->error, fallback, live_sess_ai_offline_locked());
            out->net_connected = g_live.net_connected;
            out->cloud_online = g_live.cloud_online;
            live_view_ai_start_error_locked(out->start_error);
        }
        live_sess_hold_final_audio_locked(rtc);
        out->started = g_live.fg_rtc_started;
        if (failure->stop_rtc && rtc && out->started && worker_live(g_live.ai.worker))
            g_live.ai.cancel_drain_rtc_gen = rtc;
        idle_locked();
        live_sess_clear_ai_handoff_locked();
        live_view_count_last_failures_locked();
        live_publish_locked();
    }
    live_lock_release();
    return match;
}

static void retire(uint64_t rtc, bool stop_rtc)
{
    if (rtc) {
        (void)live_sess_stop_pump_if_running(rtc);
        (void)live_sess_stop_media_for_gen(rtc);
        if (stop_rtc && stop_and_drain(rtc, false)) return;
    }
    live_sess_lease_release_owner(&g_live.fg_lease);
}

static bool take_failure(ai_failure_info_t *failure)
{
    live_lock_acquire();
    live_ai_domain_t *ai = &g_live.ai;
    const bool pending = ai->failure != AI_FAIL_NONE;
    if (pending) {
        *failure = (ai_failure_info_t){
            .biz = ai->fail_biz_gen, .rtc = ai->fail_rtc_gen, .stage = ai->fail_stage,
            .error = ai->fail_err, .stop_rtc = ai->failure == AI_FAIL_STOP_RTC,
        };
        clear_failure_locked();
    }
    live_lock_release();
    return pending;
}

/* AI timers and lifecycle. */
static bool expired(uint32_t token, bool handshake, uint64_t *biz, uint64_t *rtc, bool *started)
{
    live_lock_acquire();
    const uint64_t timer_gen = handshake ? g_live.ai.handshake_timer_gen : g_live.ai.connect_timer_gen;
    const bool due = live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
        g_live.fg_rtc_gen && timer_gen == g_live.fg_rtc_gen && (uint32_t)timer_gen == token &&
        ai_timeout_due(g_live.ai.phase, handshake ? AI_WAIT_ACK : AI_CONNECTING);
    if (due) {
        if (handshake) {
            g_live.ai.handshake_timer_id = 0U;
            g_live.ai.handshake_timer_gen = 0U;
        } else {
            g_live.ai.connect_timer_id = 0U;
            g_live.ai.connect_timer_gen = 0U;
        }
        *biz = live_snap_locked()->ai.generation;
        *rtc = g_live.fg_rtc_gen;
        *started = g_live.fg_rtc_started;
    }
    live_lock_release();
    return due;
}

static bool arm(const ai_tx_t *tx, uint32_t tid, const char *req_id)
{
    live_lock_acquire();
    const bool current = live_snap_locked()->ai.generation == tx->biz && g_live.fg_rtc_gen == tx->rtc &&
                         live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING;
    if (current) {
        live_sess_cancel_ai_connect_timer_locked();
        if (req_id) {
            live_sess_cancel_ai_handshake_timer_locked();
            g_live.ai.handshake_timer_id = tid;
            g_live.ai.handshake_timer_gen = tx->rtc;
            memcpy(g_live.ai.request_id, req_id, sizeof g_live.ai.request_id);
            (void)ai_step(&g_live.ai.phase, AI_SEND);
        } else {
            g_live.ai.connect_timer_id = tid;
            g_live.ai.connect_timer_gen = tx->rtc;
        }
    }
    live_lock_release();
    if (!current) xiaotai_timer_cancel(tid);
    return current;
}

static uint32_t timeout_ms(void)
{
    live_lock_acquire();
    const uint32_t conn_timeout =
        g_live.ai.connect_timeout_ms ? g_live.ai.connect_timeout_ms : LIVE_AI_CONNECT_TIMEOUT_MS;
    live_lock_release();
    return conn_timeout;
}

static bool activate(uint64_t biz, uint64_t rtc, ai_event_t event)
{
    live_lock_acquire();
    const bool current = live_snap_locked()->ai.generation == biz &&
        (event == AI_LOCAL_START || (g_live.fg_rtc_gen == rtc &&
                                    live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING));
    if (current) {
        (void)ai_step(&g_live.ai.phase, event);
        if (event == AI_ACCEPT) {
            g_live.ai.request_id[0] = '\0';
            g_live.ai.round_started = false;
        }
        live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
        live_view_set_ai_phase_locked(XIAOTAI_UI_AI_LISTENING);
        live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
        g_live.ai.start_us = xiaotai_time_us();
        live_view_count_rounds_locked();
        live_publish_locked();
    }
    live_lock_release();
    return current;
}

static void prepared(uint64_t rtc_gen)
{
    live_lock_acquire();
    g_live.media_gen = rtc_gen;
    live_lock_release();
}

static void media_failed(uint64_t rtc_gen, xiaotai_media_status_t mst)
{
    (void)live_sess_stop_media_for_gen(rtc_gen);
    live_lock_acquire();
    g_live.fg_rtc_gen = 0U;
    live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
    live_sess_clear_ai_protocol_locked();
    if (mst == XIAOTAI_MEDIA_NO_MEMORY) live_view_set_no_memory_locked(1U);
    live_view_ai_start_error_locked(live_sess_ai_media_error(mst));
    live_view_count_last_failures_locked();
    live_publish_locked();
    live_lock_release();
    live_sess_lease_release_owner(&g_live.fg_lease);
}

static void remote_end(uint64_t biz_gen, uint64_t rtc_gen)
{
    live_lock_acquire();
    if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING &&
        live_snap_locked()->ai.generation == biz_gen &&
        g_live.fg_rtc_gen == rtc_gen) {
        g_live.ai.handoff_remote_ended = true;
    }
    live_lock_release();
}

static void teardown(void)
{
    (void)live_sess_teardown_fg_activity_owner();
}

static bool cut(uint64_t rtc)
{
    return live_opening_owner(rtc, OPEN_CUT);
}

static bool prepare_end(uint64_t rtc)
{
    (void)live_sess_stop_pump_if_running(rtc);
    (void)live_sess_stop_media_for_gen(rtc);
    live_lock_acquire();
    const bool draining = rtc && !g_live.ai.io_stopping;
    const bool hold = draining && g_live.fg_lease.active;
    if (draining) {
        g_live.draining_rtc_gen = rtc;
        g_live.ai.end_stop_rtc_gen = rtc;
        if (hold) g_live.fg_lease_draining_rtc_gen = rtc;
    }
    live_lock_release();
    return hold;
}

static void finish_end(uint64_t rtc, bool queued, bool hold)
{
    if (queued) {
        live_sess_arm_rtc_drain_retry_owner(rtc);
    } else {
        live_lock_acquire();
        if (g_live.ai.end_stop_rtc_gen == rtc) g_live.ai.end_stop_rtc_gen = 0U;
        if (rtc && worker_live(g_live.ai.worker)) g_live.ai.cancel_drain_rtc_gen = rtc;
        live_lock_release();
        hold = stop_and_drain(rtc, true);
    }
    if (!hold) live_sess_lease_release_owner(&g_live.fg_lease);
}

const ai_session_ops_t ai_session_owner = {
    .take_failure = take_failure, .reject = reject, .retire = retire,
    .prepare_end = prepare_end, .finish_end = finish_end,
    .enqueue = live_sess_enqueue_ai_io, .teardown = teardown,
    .remote_end = remote_end, .ring_stop = live_ring_stop_owner, .ring_start = live_ring_start_owner,
    .prepared = prepared, .media_failed = media_failed, .activate = activate, .timeout_ms = timeout_ms,
    .arm = arm, .expired = expired,
    .stale = live_diag_count_stale, .cut = cut,
};

static ai_tx_t tx_for(live_ai_io_op_t *op)
{
    return (ai_tx_t){.item = op, .packet = &op->packet, .biz = op->biz_gen, .rtc = op->rtc_gen,
                     .can_send = op->cs && op->cops.rtc_send_command};
}
#endif

void live_sess_continue_ai_with_lease_owner(uint64_t gen)
{
#if XIAOTAI_FEATURE_AI_TALK
    live_lock_acquire();
    if (ai_start_blocked_locked(true)) {
        const unsigned reason = live_snap_locked()->ai_start_error;
        live_publish_locked();
        live_lock_release();
        XIAOTAI_LOGW(LIVE_TAG, "ai start blocked after lease: gen=%llu reason=%u", (unsigned long long)gen, reason);
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_has_access = false;
    g_live.fg_rtc_started = false;
    live_sess_clear_ai_protocol_locked();
    live_view_set_ai_generation_locked(gen);
    live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_CONNECTING);
    live_view_set_ai_elapsed_s_locked(0U);
    live_view_set_no_memory_locked(0U);
    live_ai_io_op_t op = {.kind = LIVE_AI_IO_CONNECT, .biz_gen = gen, .rtc_gen = rtc_gen,
                          .cs = g_live.cloud_session, .cops = g_live.cloud_ops};
    const bool has_cloud = g_live.has_cloud_ops && op.cs;
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    live_publish_locked();
    live_lock_release();
    const ai_tx_t tx = tx_for(&op);
    ai_start_session(&ai_session_owner, &tx, mops, has_cloud);
#else
    (void)gen;
#endif
}

void live_sess_start_ai_owner(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    live_lock_acquire();
    /* Voice wake enters here directly. Queued starts may follow another
     * attempt whose failure was published after admission. */
    live_view_ai_start_error_locked(XIAOTAI_UI_AI_START_ERROR_NONE);
    if (g_live.ai.transfer == AI_DRAIN) live_sess_clear_ai_handoff_locked();
    if (ai_start_blocked_locked(false)) {
        const unsigned reason = live_snap_locked()->ai_start_error;
        live_lock_release();
        XIAOTAI_LOGW(LIVE_TAG, "ai start blocked: reason=%u", reason);
        return;
    }
    const uint64_t gen = live_alloc_gen_locked();
    live_lock_release();

    const ai_grant_t grant = ai_request_grant(gen, LIVE_AI_HANDOFF_NONE, false, false, LIVE_LEASE_HANDOFF_TIMEOUT_US);
    const xiaotai_lease_key_t key = grant.key;
    if (grant.error) {
        live_lock_acquire();
        live_view_ai_start_error_locked(ai_start_error(grant.error, XIAOTAI_UI_AI_START_ERROR_OTHER, false));
        live_view_count_last_failures_locked();
        live_publish_locked();
        live_lock_release();
        if (key.id) {
            live_lease_t lease = {.key = key, .active = true};
            live_sess_lease_release_owner(&lease);
        }
        return;
    }

    const live_lease_t lease = {.key = key, .mask = grant.mask, .active = true, .granted = grant.granted};
    if (grant.granted) {
        live_lock_acquire();
        g_live.fg_lease = lease;
        g_live.fg_lease_draining_rtc_gen = 0U;
        live_lock_release();
        live_sess_continue_ai_with_lease_owner(gen);
        return;
    }

    live_lock_acquire();
    g_live.pending_fg = (live_pending_fg_t){
        .kind = LIVE_PENDING_FG_AI,
        .lease = lease,
        .biz_gen = gen,
    };
    live_publish_locked();
    live_lock_release();
#endif
}

bool live_sess_ai_can_interrupt_locked(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    return live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE && ai_handshake_complete(g_live.ai.phase) &&
           g_live.ai.interrupt.size && (g_live.ai.phase != AI_CUT || g_live.ai.drain_deadline) &&
           g_live.ai.transfer != AI_REPLY && !g_live.ai.io_stopping && g_live.fg_rtc_gen;
#else
    return false;
#endif
}

#if XIAOTAI_FEATURE_AI_TALK
void live_sess_ai_interrupt_action_owner(uint64_t generation)
{
    live_ai_io_op_t op = {.kind = LIVE_AI_IO_INTERRUPT, .biz_gen = generation};
    live_lock_acquire();
    const bool valid = generation && live_snap_locked()->ai.generation == generation &&
                       live_sess_ai_can_interrupt_locked();
    const bool ending = valid && g_live.ai.drain_deadline;
    if (valid) {
        op.rtc_gen = g_live.fg_rtc_gen;
        op.cs = g_live.cloud_session;
        op.cops = g_live.cloud_ops;
        op.packet = g_live.ai.interrupt;
        live_view_clear_caption_locked();
        (void)ai_step(&g_live.ai.phase, ending ? AI_LOCAL_FINISH : AI_INTERRUPT);
        live_view_set_ai_phase_locked(XIAOTAI_UI_AI_LISTENING);
        live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
        live_publish_locked();
    }
    live_lock_release();
    if (valid) {
        const ai_tx_t tx = tx_for(&op);
        ai_interrupt(&ai_session_owner, &tx, live_media_ops(), ending);
    }
    xiaotai_live_wipe(&op, sizeof op);
}

void live_sess_ai_submit_action_owner(uint64_t generation)
{
    live_ai_io_op_t op = {.kind = LIVE_AI_IO_SEND_CMD, .biz_gen = generation};
    live_lock_acquire();
    const bool ready = live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
                       live_snap_locked()->ai.generation == generation && ai_handshake_complete(g_live.ai.phase);
    if (ready) {
        op.rtc_gen = g_live.fg_rtc_gen;
        op.cs = g_live.cloud_session;
        op.cops = g_live.cloud_ops;
        live_view_set_ai_phase_locked(XIAOTAI_UI_AI_THINKING);
        live_publish_locked();
    }
    live_lock_release();
    if (!ready) {
        live_diag_count_stale();
        return;
    }
    const ai_tx_t tx = tx_for(&op);
    ai_submit_speech(&ai_session_owner, &tx);
}

void live_sess_ai_stop_action_owner(uint64_t generation)
{
    live_ai_io_op_t op = {.kind = LIVE_AI_IO_END_AND_STOP, .biz_gen = generation};
    live_lock_acquire();
    if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_IDLE || live_snap_locked()->ai.generation != generation) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    op.rtc_gen = g_live.fg_rtc_gen;
    op.cs = g_live.cloud_session;
    op.cops = g_live.cloud_ops;
    ai_tx_t tx = tx_for(&op);
    tx.can_send = tx.can_send && ai_handshake_complete(g_live.ai.phase) && tx.rtc && g_live.has_cloud_ops;
    live_sess_hold_final_audio_locked(tx.rtc);
    if (tx.can_send) idle_locked();
    live_sess_clear_ai_handoff_locked();
    if (tx.can_send) live_publish_locked();
    live_lock_release();
    ai_stop(&tx);
}

/* ------------------------------------------- AI RTC events & signaling */

bool live_sess_ai_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!(live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE &&
          g_live.fg_rtc_gen != 0U &&
          g_live.fg_rtc_gen == ev->generation)) {
        return false;
    }
    const uint64_t biz_gen = live_snap_locked()->ai.generation;
    ai_rtc_snapshot_t snap = {
        .state = live_snap_locked()->ai.state,
        .timeout_ms = g_live.ai.handshake_timeout_ms ? g_live.ai.handshake_timeout_ms : LIVE_AI_HANDSHAKE_TIMEOUT_MS,
    };
    memcpy(snap.device_id, g_live.device_id, sizeof snap.device_id);
    memcpy(snap.role_id, g_live.ai.role_id, sizeof snap.role_id);
    const bool has_acc = g_live.fg_has_access;
    const xiaotai_cloud_service_access_ref ref = g_live.fg_access_ref;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    live_lock_release();

    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY) {
        xiaotai_err_t cerr = XIAOTAI_OK;
        if (cs && cops.rtc_connect) {
            cerr = has_acc && live_sess_busy_can_run(LIVE_BUSY_CONNECT, ev->generation)
                       ? cops.rtc_connect(cs, ev->generation, ref) : XIAOTAI_ERR_INVALID_STATE;
        }
        if (live_sess_busy_later_owner(LIVE_BUSY_CONNECT, ev->generation, cerr)) return true;
        if (cerr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "rtc_connect", cerr, true,
                                            XIAOTAI_UI_AI_START_ERROR_CONNECT);
        }
    } else {
        live_ai_io_op_t op = {.kind = LIVE_AI_IO_HANDSHAKE, .biz_gen = biz_gen, .rtc_gen = ev->generation,
                              .cs = cs, .cops = cops};
        const ai_tx_t tx = tx_for(&op);
        ai_rtc_event(&ai_session_owner, &tx, &snap, ev);
    }
    return true;
}
#endif
