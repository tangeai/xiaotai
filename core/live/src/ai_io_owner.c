// SPDX-License-Identifier: MIT
#include "live_session_internal.h"

#include <string.h>

#include "xiaotai/port/log.h"

static bool result_ready(ai_notice_t notice)
{
    live_lock_acquire();
    const ai_delivery_t slot = notice == AI_NOTICE_REPLY ? g_live.ai.reply : g_live.ai.target;
    const bool ready = !g_live.ai.io_stopping && slot == AI_READY;
    live_lock_release();
    return ready;
}

static void mark_posted(ai_notice_t notice)
{
    live_lock_acquire();
    ai_delivery_t *slot = notice == AI_NOTICE_REPLY ? &g_live.ai.reply : &g_live.ai.target;
    if (ai_result_pending(*slot)) *slot = AI_QUEUED;
    live_lock_release();
}

const ai_delivery_ops_t ai_delivery_owner = {
    .ready = result_ready, .posted = mark_posted,
    .retry = live_sess_request_drain_retry, .arm = live_sess_arm_drain_retry_owner,
};

#if XIAOTAI_FEATURE_AI_TALK
static void post_ai_handoff_done(uint64_t biz_gen, uint64_t rtc_gen, bool reply_failed)
{
    live_lock_acquire();
    const bool match = !g_live.ai.io_stopping &&
                       live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING &&
                       live_snap_locked()->ai.generation == biz_gen &&
                       g_live.fg_rtc_gen == rtc_gen;
    if (match) {
        g_live.ai.reply = AI_READY;
        g_live.ai.handoff_reply_failed = reply_failed;
    }
    live_lock_release();

    if (match) ai_post_notice(AI_NOTICE_REPLY);
}
#endif
#if CORE_ANY_CALL || XIAOTAI_FEATURE_ROOM
static void post_ai_handoff_target_done(live_ai_handoff_kind_t kind, uint64_t biz_gen, uint64_t rtc_gen,
                                        uint64_t online_gen, xiaotai_err_t err, const char *stage,
                                        const char *call_room, const xiaotai_cloud_service_room *room,
                                        const xiaotai_cloud_service_access_ref *access_ref)
{
    bool post = false;
    live_lock_acquire();
    if (g_live.ai.target == AI_INFLIGHT) g_live.ai.target = AI_EMPTY;
    if (!g_live.ai.io_stopping) {
        g_live.ai.target = AI_READY;
        g_live.ai.handoff_target_kind = kind;
        g_live.ai.handoff_target_biz_gen = biz_gen;
        g_live.ai.handoff_target_rtc_gen = rtc_gen;
        g_live.ai.handoff_target_online_gen = online_gen;
        g_live.ai.handoff_target_err = err;
        g_live.ai.handoff_target_stage = stage;
        if (call_room && call_room[0]) {
            live_copy_utf8(g_live.ai.handoff_target_call_room, sizeof g_live.ai.handoff_target_call_room, call_room);
        } else {
            g_live.ai.handoff_target_call_room[0] = '\0';
        }
        if (room) g_live.ai.handoff_target_room = *room;
        else memset(&g_live.ai.handoff_target_room, 0, sizeof g_live.ai.handoff_target_room);
        if (access_ref) g_live.ai.handoff_target_access_ref = *access_ref;
        else memset(&g_live.ai.handoff_target_access_ref, 0, sizeof g_live.ai.handoff_target_access_ref);
        post = true;
    } else if (kind == LIVE_AI_HANDOFF_DEVICE_CALL && !err) {
        /* Reset sealed admission before the worker could publish its result. */
        live_sess_cancel_late_dial_locked(online_gen, biz_gen, call_room);
    }
    live_lock_release();
    if (post) ai_post_notice(AI_NOTICE_TARGET);
}
#endif
#if XIAOTAI_FEATURE_AI_TALK
static void post_ai_io_fail(uint64_t biz_gen, uint64_t rtc_gen, const char *stage, xiaotai_err_t err, bool stop_rtc)
{
    /* Static failure slot inside g_live: zero heap allocation (immune to OOM). */
    live_lock_acquire();
    const bool match = !g_live.ai.io_stopping &&
                       live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE &&
                       live_snap_locked()->ai.generation == biz_gen &&
                       g_live.fg_rtc_gen == rtc_gen;
    if (match) {
        g_live.ai.fail_biz_gen = biz_gen;
        g_live.ai.fail_rtc_gen = rtc_gen;
        g_live.ai.fail_stage = stage;
        g_live.ai.fail_err = err;
        g_live.ai.failure = stop_rtc ? AI_FAIL_STOP_RTC : AI_FAIL_LOCAL;
    }
    live_lock_release();
    if (match) ai_post_notice(AI_NOTICE_FAILURE);
}

/* ------------------------------------------- AI worker operations */

static bool ai_start_current_locked(const live_ai_io_op_t *op)
{
    return !g_live.ai.io_stopping && live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
           live_snap_locked()->ai.generation == op->biz_gen && g_live.fg_rtc_gen == op->rtc_gen;
}

/* The session can advance while rtc_start or the handshake command runs. */
static bool ai_session_current_locked(const live_ai_io_op_t *op)
{
    return !g_live.ai.io_stopping && live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE &&
           live_snap_locked()->ai.generation == op->biz_gen && g_live.fg_rtc_gen == op->rtc_gen;
}

static bool ai_start_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool match = ai_start_current_locked(op);
    live_lock_release();
    return match;
}

static bool command_current_locked(const live_ai_io_op_t *op)
{
    const bool handoff = op->kind == LIVE_AI_IO_TOOL_HANDOFF;
    return !g_live.ai.io_stopping && g_live_variant.account != ACCOUNT_REVOKED && g_live.cloud_session == op->cs &&
           live_snap_locked()->ai.generation == op->biz_gen && g_live.fg_rtc_gen == op->rtc_gen &&
           (handoff ? live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING &&
                      g_live.ai.transfer == AI_REPLY && g_live.ai.handoff_cancel_biz_gen != op->biz_gen &&
                      !g_live.ai.handoff_remote_ended && g_live.ai.handoff_remote_end_rtc_gen != op->rtc_gen &&
                      g_live.online_gen == g_live.ai.handoff.online_gen
                    : live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
                      g_live.online_gen == op->online_gen);
}

static bool command_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool match = command_current_locked(op);
    live_lock_release();
    return match;
}

#endif
#if CORE_ANY_CALL || XIAOTAI_FEATURE_ROOM
static bool target_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool valid = g_live.cloud_session == op->cs && g_live.online_gen == op->online_gen &&
                       (op->kind == LIVE_CALL_DIAL
                            ? (op->wechat || op->biz_gen > g_live_variant.account_epoch) &&
                              live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING &&
                              live_snap_locked()->call.generation == op->biz_gen &&
                              !live_sess_deadline_expired(g_live.call.answer_deadline_us)
                            : live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                              live_snap_locked()->room.generation == op->biz_gen && g_live.fg_rtc_gen == op->rtc_gen);
    live_lock_release();
    return valid;
}
#endif
#if XIAOTAI_FEATURE_AI_TALK
static ai_admission_t admit(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool still_connecting = ai_start_current_locked(op);
    const bool behind_call = still_connecting && live_sess_call_end_pending_locked();
    live_lock_release();
    return !still_connecting ? AI_STALE : behind_call ? AI_DEFER : AI_PROCEED;
}

static xiaotai_err_t requeue(const live_ai_io_op_t *op)
{
    /* Yield while the last call still owns its access slot. */
    (void)live_sess_wait_progress(xiaotai_time_us() + 20000LL, 20U);
    return live_sess_enqueue_ai_io(op);
}

static bool accept_access(const live_ai_io_op_t *op, xiaotai_cloud_service_access_ref ref,
                          const char *role_id, uint64_t *older)
{
    live_lock_acquire();
    const bool valid_before_rtc = ai_start_current_locked(op);
    if (valid_before_rtc) {
        g_live.fg_access_ref = ref;
        g_live.fg_has_access = true;
        g_live.fg_rtc_started = true;
        live_copy_utf8(g_live.ai.role_id, sizeof g_live.ai.role_id, role_id);
        if (g_live.draining_rtc_gen != 0U && g_live.draining_rtc_gen < op->rtc_gen) {
            *older = g_live.draining_rtc_gen;
        }
    }
    live_lock_release();
    return valid_before_rtc;
}

static void retry_drain(void)
{
    live_lock_acquire();
    const uint64_t pending_drain = g_live.draining_rtc_gen;
    live_lock_release();
    if (pending_drain != 0U) {
        live_sess_request_rtc_drain_retry(pending_drain);
    }
}

static bool started(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool valid_after_rtc = ai_session_current_locked(op);
    if (valid_after_rtc) {
        live_sess_clear_older_draining_locked(op->rtc_gen);
    } else if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < op->rtc_gen) {
        g_live.draining_rtc_gen = op->rtc_gen;
    }
    live_lock_release();
    return valid_after_rtc;
}

static void mark_handshake_drain_locked(const live_ai_io_op_t *op)
{
    if (g_live.ai.io_stopping) return;
    if (g_live.ai.cancel_drain_rtc_gen == op->rtc_gen) {
        g_live.ai.cancel_drain_rtc_gen = 0U;
    }
    if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < op->rtc_gen) {
        g_live.draining_rtc_gen = op->rtc_gen;
    }
}

static bool handshake(const live_ai_io_op_t *op, bool sent)
{
    live_lock_acquire();
    const bool valid = sent ? ai_session_current_locked(op) : ai_start_current_locked(op);
    if (!valid) mark_handshake_drain_locked(op);
    live_lock_release();
    return valid;
}

static void ended(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    /* CLOSED may be published before RTC_IDLE gives back the cloud
     * business slot. Serialize the registered drain with its owner-side
     * CLOSED handler so a resumed listener cannot race that last call. */
    const bool owner_drain = !g_live.ai.io_stopping && op->rtc_gen != 0U &&
                             g_live.draining_rtc_gen == op->rtc_gen;
    if (g_live.ai.end_stop_rtc_gen == op->rtc_gen) {
        g_live.ai.end_stop_rtc_gen = 0U;
    }
    live_lock_release();
    if (!owner_drain && op->cs && op->cops.rtc_start && op->rtc_gen != 0U) {
        live_sess_drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
    } else {
        live_sess_post_wire_drain_if_needed();
    }
}

static bool ending(const live_ai_io_op_t *op, live_audio_gate_t *gate)
{
    live_lock_acquire();
    *gate = g_live_audio_gate;
    const bool still_ending = !g_live.ai.io_stopping &&
                              g_live.ai.transfer == AI_REPLY &&
                              live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING &&
                              live_snap_locked()->ai.generation == op->biz_gen &&
                              g_live.fg_rtc_gen == op->rtc_gen;
    live_lock_release();
    return still_ending;
}

static xiaotai_err_t resume(const live_ai_io_op_t *op, live_audio_gate_t gate, uint64_t ticket)
{
    live_lock_acquire();
    const xiaotai_err_t err = command_current_locked(op) ? gate.resume(op->rtc_gen, ticket) : XIAOTAI_OK;
    live_lock_release();
    return err;
}
#endif
#if XIAOTAI_FEATURE_WECHAT
static void record_voip_attempt(const live_ai_io_op_t *op)
{
    const live_sess_voip_attempt_t attempt = {op->cs, op->cops.voip_cancel, op->biz_gen};
    live_lock_acquire();
    const bool same_wx = !g_live.ai.io_stopping && g_live.cloud_online &&
                         g_live.online_gen == op->online_gen && live_snap_locked()->call_is_wechat &&
                         !live_snap_locked()->call.incoming && live_snap_locked()->call.generation == op->biz_gen &&
                         (live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING ||
                          live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING ||
                          live_snap_locked()->call.state == XIAOTAI_UI_CALL_CONNECTING ||
                          live_snap_locked()->call.state == XIAOTAI_UI_CALL_TALKING);
    const bool peer_ended = live_snap_locked()->call.generation == op->biz_gen &&
                            live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE &&
                            (live_snap_locked()->call.end_reason == XIAOTAI_UI_PEER_CANCEL ||
                             live_snap_locked()->call.end_reason == XIAOTAI_UI_PEER_REJECT ||
                             live_snap_locked()->call.end_reason == XIAOTAI_UI_PEER_HANGUP);
    if (g_live_variant.account != ACCOUNT_REVOKED) {
        if (same_wx) g_sess.outgoing = attempt;
        else if (!peer_ended) g_sess.cancel_pending = attempt;
    }
    live_lock_release();
}
#endif
#if CORE_ANY_CALL
static join_status_t check_dial(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool same_dial = !g_live.ai.io_stopping &&
                           live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING &&
                           live_snap_locked()->call.generation == op->biz_gen;
    const bool valid = same_dial && (op->wechat || op->biz_gen > g_live_variant.account_epoch) &&
                       g_live.cloud_online && g_live.online_gen == op->online_gen &&
                       !live_sess_deadline_expired(g_live.call.answer_deadline_us);
    const bool still_open_offline = same_dial && !valid;
    if (!valid && !still_open_offline && g_live.ai.target == AI_INFLIGHT) g_live.ai.target = AI_EMPTY;
    live_lock_release();
    return valid ? JOIN_CURRENT : still_open_offline ? JOIN_OFFLINE : JOIN_STALE;
}
#endif
#if XIAOTAI_FEATURE_ROOM
/* Recheck at every cloud boundary. A stale generation has no owner
 * result; an offline but still open room needs a terminal result. */

static join_status_t check_room_target(const live_ai_io_op_t *op, const char *assigned_id)
{
    live_lock_acquire();
    const bool same_room = !g_live.ai.io_stopping &&
                           live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                           live_snap_locked()->room.generation == op->biz_gen &&
                           g_live.fg_rtc_gen == op->rtc_gen;
    join_status_t status = JOIN_CURRENT;
    if (!same_room) {
        if (g_live.ai.target == AI_INFLIGHT) g_live.ai.target = AI_EMPTY;
        status = JOIN_STALE;
    } else if (!g_live.cloud_online || g_live.online_gen != op->online_gen) {
        status = JOIN_OFFLINE;
    } else if (assigned_id) {
        /* Only the owner commits the active room. Reserve its ID under
         * the same lock so a close during token fetch can be matched. */
        if (live_sess_room_id_closed_during_join_locked(op->rtc_gen, assigned_id)) {
            status = JOIN_CLOSED;
        } else {
            live_copy_utf8(g_live.ai.handoff_target_pending_room_id,
                           sizeof g_live.ai.handoff_target_pending_room_id, assigned_id);
        }
    }
    live_lock_release();
    return status;
}

#endif

void live_sess_ai_exec_io_op(live_ai_io_op_t *op)
{
    if (!op) return;
#if XIAOTAI_FEATURE_AI_TALK || CORE_ANY_CALL || XIAOTAI_FEATURE_ROOM
    static const ai_worker_ops_t owner = {
        .again = live_sess_busy_again,
#if XIAOTAI_FEATURE_AI_TALK
        .admit = admit, .requeue = requeue, .connecting = ai_start_current, .command = command_current,
        .access = accept_access, .started = started, .retry_drain = retry_drain, .handshake = handshake,
        .ending = ending, .resume = resume, .failed = post_ai_io_fail, .replied = post_ai_handoff_done,
        .ended = ended, .drain = live_sess_drain_cancelled_rtc_worker, .after_command = live_sess_post_op_drain_if_needed,
#endif
#if CORE_ANY_CALL || XIAOTAI_FEATURE_ROOM
        .target = target_current, .completed = post_ai_handoff_target_done,
#endif
#if CORE_ANY_CALL
        .dial = check_dial,
#endif
#if XIAOTAI_FEATURE_WECHAT
        .attempted = record_voip_attempt,
#endif
#if XIAOTAI_FEATURE_ROOM
        .join = check_room_target, .room_log = live_sess_room_log,
#endif
    };
    ai_work_t job = {
        .owner = &owner, .item = op, .biz_gen = op->biz_gen, .rtc_gen = op->rtc_gen,
        .online_gen = op->online_gen, .cs = op->cs, .cops = &op->cops, .packet = &op->packet,
        .wechat = op->wechat, .video = op->video, .dir = op->dir,
    };
    switch (op->kind) {
#if XIAOTAI_FEATURE_AI_TALK
    case LIVE_AI_IO_CONNECT: ai_connect_worker(&job); break;
    case LIVE_AI_IO_HANDSHAKE: ai_handshake_worker(&job); break;
    case LIVE_AI_IO_INTERRUPT:
    case LIVE_AI_IO_SEND_CMD: ai_command_worker(&job, op->kind == LIVE_AI_IO_INTERRUPT); break;
    case LIVE_AI_IO_END_AND_STOP: ai_end_worker(&job); break;
    case LIVE_AI_IO_TOOL_HANDOFF: ai_reply_worker(&job); break;
#endif
#if CORE_ANY_CALL
    case LIVE_CALL_DIAL:
        job.handoff = &op->handoff;
        ai_dial_worker(&job);
        break;
#endif
#if XIAOTAI_FEATURE_ROOM
    case LIVE_AI_IO_HANDOFF_ROOM:
        job.handoff = &op->handoff;
        ai_join_worker(&job);
        break;
#endif
    default: break;
    }
#endif
}
