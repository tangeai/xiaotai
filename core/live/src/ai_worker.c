// SPDX-License-Identifier: MIT
#include "live_session_internal.h"

#include <string.h>

#include "xiaotai/port/log.h"

#if XIAOTAI_FEATURE_AI_TALK
static void ai_io_fail_job(void *ctx)
{
    (void)ctx;
    live_sess_flush_pending_ai_fail_owner();
}

static void ai_handoff_done_job(void *ctx)
{
    (void)ctx;
    live_sess_flush_pending_ai_handoff_owner();
}
#endif

static void ai_handoff_target_done_job(void *ctx)
{
    (void)ctx;
    live_sess_flush_pending_ai_handoff_target_owner();
}

void live_sess_ai_post_handoff_done_job_owner(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    bool need_post = false;
    live_lock_acquire();
    if (!g_live.ai.io_stopping && g_live.ai.reply == AI_READY) {
        need_post = true;
    }
    live_lock_release();
    if (!need_post) return;
    /* Enqueue to the tail of the owner FIFO so any already-queued terminal bus
     * event (e.g. XIAOTAI_EVENT_CLOUD_SERVICE_RTC) always runs strictly before
     * evaluating ai_handoff_reply_failed (Memo #2). */
    if (xiaotai_run(ai_handoff_done_job, NULL) == XIAOTAI_OK) {
        live_lock_acquire();
        if (ai_result_pending(g_live.ai.reply)) g_live.ai.reply = AI_QUEUED;
        live_lock_release();
    } else {
        live_sess_arm_drain_retry_owner();
    }
#endif
}

void live_sess_ai_post_handoff_target_done_job_owner(void)
{
    bool need_post = false;
    live_lock_acquire();
    if (!g_live.ai.io_stopping && g_live.ai.target == AI_READY) {
        need_post = true;
    }
    live_lock_release();
    if (!need_post) return;
    if (xiaotai_run(ai_handoff_target_done_job, NULL) == XIAOTAI_OK) {
        live_lock_acquire();
        if (ai_result_pending(g_live.ai.target)) g_live.ai.target = AI_QUEUED;
        live_lock_release();
    } else {
        live_sess_arm_drain_retry_owner();
    }
}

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

    if (!match || !xiaotai_framework_active()) return;

    if (xiaotai_run(ai_handoff_done_job, NULL) == XIAOTAI_OK) {
        live_lock_acquire();
        if (ai_result_pending(g_live.ai.reply)) g_live.ai.reply = AI_QUEUED;
        live_lock_release();
    } else {
        live_sess_request_drain_retry();
    }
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

    if (!post || !xiaotai_framework_active()) return;

    if (xiaotai_run(ai_handoff_target_done_job, NULL) == XIAOTAI_OK) {
        live_lock_acquire();
        if (ai_result_pending(g_live.ai.target)) g_live.ai.target = AI_QUEUED;
        live_lock_release();
    } else {
        live_sess_request_drain_retry();
    }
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

    if (!match || !xiaotai_framework_active()) return;

    if (xiaotai_run(ai_io_fail_job, NULL) != XIAOTAI_OK)
        live_sess_request_drain_retry();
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

static xiaotai_err_t send_command(const live_ai_io_op_t *op, live_busy_wait_t *wait)
{
    if (!op->cops.rtc_send_command) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_err_t err;
    do {
        err = op->cops.rtc_send_command(op->cs, op->rtc_gen, op->packet.word, op->packet.payload, op->packet.size);
    } while (live_sess_busy_again(wait, err, op, command_current));
    return err;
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
static bool access_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool current = ai_start_current_locked(op) && g_live.cloud_session == op->cs &&
                         g_live.cloud_online && g_live.online_gen == op->online_gen &&
                         g_live_variant.account != ACCOUNT_REVOKED && op->biz_gen > g_live_variant.account_epoch &&
                         !live_sess_system_busy_locked();
    live_lock_release();
    return current;
}

/* One retry for a short outage. Keep the original connect timer and BUSY
 * budget. A coalesced progress wake cannot shorten or restart the backoff. */
static xiaotai_err_t fetch_access(const live_ai_io_op_t *op, live_busy_wait_t *wait,
                                  xiaotai_cloud_service_access *access)
{
    if (!op->cops.ai_access) return XIAOTAI_OK;
    xiaotai_err_t err;
    int64_t started;
    do {
        started = xiaotai_time_us();
        err = op->cops.ai_access(op->cs, access);
    } while (live_sess_busy_again(wait, err, op, access_current));
    if (err != XIAOTAI_FAIL && err != XIAOTAI_ERR_TIMEOUT) return err;

    const int64_t now = xiaotai_time_us();
    if (now - started >= 1000000LL) return err; /* Never repeat a slow request. */
    const int64_t retry_at = now + 250000LL;
    do {
        if (!access_current(op)) return err;
    } while (live_sess_wait_progress(retry_at, 10U));
    if (xiaotai_time_us() < retry_at || !access_current(op)) return err;
    err = op->cops.ai_access(op->cs, access);
    return !err && !access_current(op) ? XIAOTAI_ERR_INVALID_STATE : err;
}

static void connect_ai_worker(const live_ai_io_op_t *op)
{
    live_busy_wait_t wait = {0};
    live_lock_acquire();
    const bool still_connecting = ai_start_current_locked(op);
    const bool behind_call = still_connecting && live_sess_call_end_pending_locked();
    live_lock_release();
    if (!still_connecting) return;
    if (behind_call) {
        /* Access asked for now goes away with the last call. Yield to other jobs. */
        (void)live_sess_wait_progress(xiaotai_time_us() + 20000LL, 20U);
        const xiaotai_err_t qerr = live_sess_enqueue_ai_io(op);
        if (qerr != XIAOTAI_OK) post_ai_io_fail(op->biz_gen, op->rtc_gen, "requeue", qerr, false);
        return;
    }

    xiaotai_cloud_service_access acc = {0};
    xiaotai_err_t cerr = fetch_access(op, &wait, &acc);
    if (cerr != XIAOTAI_OK) {
        post_ai_io_fail(op->biz_gen, op->rtc_gen, "ai_access", cerr, false);
        return;
    }

    char role_id[65] = {0};
    if (op->cops.ai_role_id) {
        xiaotai_err_t rerr;
        do {
            rerr = op->cops.ai_role_id(op->cs, acc.ref, role_id, sizeof role_id);
        } while (live_sess_busy_again(&wait, rerr, op, ai_start_current));
        if (rerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "ai role_id read failed: gen=%llu err=%d", (unsigned long long)op->biz_gen,
                         (int)rerr);
            role_id[0] = '\0';
        }
    }

    uint64_t older_drain_gen = 0U;
    live_lock_acquire();
    const bool valid_before_rtc = ai_start_current_locked(op);
    if (valid_before_rtc) {
        g_live.fg_access_ref = acc.ref;
        g_live.fg_has_access = true;
        g_live.fg_rtc_started = true;
        live_copy_utf8(g_live.ai.role_id, sizeof g_live.ai.role_id, role_id);
        if (g_live.draining_rtc_gen != 0U && g_live.draining_rtc_gen < op->rtc_gen) {
            older_drain_gen = g_live.draining_rtc_gen;
        }
    }
    live_lock_release();
    if (!valid_before_rtc) {
        XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during ai_access: gen=%llu", (unsigned long long)op->biz_gen);
        return;
    }

    if (older_drain_gen != 0U) {
        live_sess_drain_cancelled_rtc_worker(op->cs, &op->cops, older_drain_gen);
        if (!ai_start_current(op)) return;
    }

    do {
        cerr = op->cops.rtc_start ? op->cops.rtc_start(op->cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, op->rtc_gen)
                                  : XIAOTAI_OK;
    } while (live_sess_busy_again(&wait, cerr, op, ai_start_current));
    if (cerr != XIAOTAI_OK) {
        live_lock_acquire();
        const uint64_t pending_drain = g_live.draining_rtc_gen;
        live_lock_release();
        if (pending_drain != 0U) {
            live_sess_request_rtc_drain_retry(pending_drain);
        }
        post_ai_io_fail(op->biz_gen, op->rtc_gen, "rtc_start", cerr, false);
        return;
    }

    live_lock_acquire();
    const bool valid_after_rtc = ai_session_current_locked(op);
    if (valid_after_rtc) {
        live_sess_clear_older_draining_locked(op->rtc_gen);
    } else if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < op->rtc_gen) {
        g_live.draining_rtc_gen = op->rtc_gen;
    }
    live_lock_release();

    if (!valid_after_rtc) {
        XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during rtc_start: gen=%llu rtc_gen=%llu",
                     (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
        live_sess_drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
    }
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

static void handshake_ai_worker(const live_ai_io_op_t *op)
{
    live_busy_wait_t wait = {0};
    if (!ai_start_current(op)) {
        live_sess_post_op_drain_if_needed(op->cs, &op->cops, op->rtc_gen);
        return;
    }

    xiaotai_err_t serr = XIAOTAI_OK;
    if (op->cops.rtc_subscribe_audio) {
        do {
            serr = op->cops.rtc_subscribe_audio(op->cs, op->rtc_gen, LIVE_AUDIO_STREAM_AI, true);
        } while (live_sess_busy_again(&wait, serr, op, ai_start_current));
    }

    /* Re-verify cancellation AFTER rtc_subscribe_audio releases BUSINESS:
     * never send start_session for a hung-up session, and immediately issue
     * real RTC_IDLE drain so the old RTC cannot stay occupying the slot! */
    live_lock_acquire();
    const bool valid_after_sub = ai_start_current_locked(op);
    if (!valid_after_sub) mark_handshake_drain_locked(op);
    live_lock_release();
    if (!valid_after_sub) {
        XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during rtc_subscribe_audio: gen=%llu rtc_gen=%llu",
                     (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
        live_sess_drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
        return;
    }
    if (serr != XIAOTAI_OK) {
        post_ai_io_fail(op->biz_gen, op->rtc_gen, "rtc_subscribe_audio", serr, true);
        return;
    }

    xiaotai_err_t cerr;
    do {
        cerr = op->cops.rtc_send_command
                   ? op->cops.rtc_send_command(op->cs, op->rtc_gen, op->packet.word, op->packet.payload, op->packet.size)
                   : XIAOTAI_ERR_NOT_SUPPORTED;
    } while (live_sess_busy_again(&wait, cerr, op, ai_start_current));

    live_lock_acquire();
    const bool valid_after_cmd = ai_session_current_locked(op);
    if (!valid_after_cmd) mark_handshake_drain_locked(op);
    live_lock_release();
    if (!valid_after_cmd) {
        live_sess_drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
        return;
    }
    if (cerr != XIAOTAI_OK) {
        post_ai_io_fail(op->biz_gen, op->rtc_gen, "start_session_send", cerr, true);
        return;
    }
    XIAOTAI_LOGI(LIVE_TAG, "ai start_session sent: gen=%llu rtc_gen=%llu",
                 (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
}

static void send_ai_command_worker(const live_ai_io_op_t *op)
{
    live_busy_wait_t wait = {0};
    if (command_current(op)) {
        const xiaotai_err_t cerr = send_command(op, &wait);
        if (cerr != XIAOTAI_OK) {
            if (op->kind == LIVE_AI_IO_INTERRUPT && command_current(op))
                post_ai_io_fail(op->biz_gen, op->rtc_gen, "interrupt_send", cerr, true);
            XIAOTAI_LOGW(LIVE_TAG, "ai command send failed: gen=%llu rtc_gen=%llu word=0x%lx err=%d",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen,
                         (unsigned long)op->packet.word, (int)cerr);
        }
    }
    live_sess_post_op_drain_if_needed(op->cs, &op->cops, op->rtc_gen);
}

static void end_ai_worker(const live_ai_io_op_t *op)
{
    if (op->cs && op->cops.rtc_send_command && op->packet.size > 0U) {
        const xiaotai_err_t cerr =
            op->cops.rtc_send_command(op->cs, op->rtc_gen, op->packet.word, op->packet.payload, op->packet.size);
        if (cerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "ai end_session send failed: gen=%llu rtc_gen=%llu err=%d",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)cerr);
        }
    }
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

static void reply_to_handoff_worker(live_ai_io_op_t *op)
{
    live_busy_wait_t wait = {0};
    live_lock_acquire();
    const live_audio_gate_t gate = g_live_audio_gate;
    const bool still_ending = !g_live.ai.io_stopping &&
                              g_live.ai.transfer == AI_REPLY &&
                              live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING &&
                              live_snap_locked()->ai.generation == op->biz_gen &&
                              g_live.fg_rtc_gen == op->rtc_gen;
    live_lock_release();
    if (!still_ending) {
        live_sess_post_op_drain_if_needed(op->cs, &op->cops, op->rtc_gen);
        return;
    }
    bool reply_failed = !command_current(op);
    /* The RTC owner can send another batch before this worker sees
     * success. Hold across the reply, including any BUSY retries. */
    uint64_t ticket = 0;
    if (!reply_failed && gate.hold) (void)gate.hold(op->rtc_gen, &ticket);
    if (!reply_failed && op->packet.size > 0U) {
        const xiaotai_err_t rerr = send_command(op, &wait);
        if (rerr == XIAOTAI_ERR_TIMEOUT) {
            /* A backend may still complete an abandoned command. Neither
             * reopen the microphone nor start an unconfirmed handoff. */
            post_ai_io_fail(op->biz_gen, op->rtc_gen, "handoff_timeout", rerr, true);
            return;
        }
        if (rerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "ai tool reply send failed: gen=%llu rtc_gen=%llu err=%d",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)rerr);
            reply_failed = true;
        }
    }
    if (!reply_failed && op->cs && op->cops.rtc_send_command && command_current(op)) {
        xiaotai_err_t eerr = xiaotai_cloud_ai_end(&op->packet);
        if (eerr == XIAOTAI_OK)
            eerr = send_command(op, &wait);
        if (eerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "ai handoff end_session send failed: gen=%llu rtc_gen=%llu err=%d",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)eerr);
        }
    }
    if (reply_failed && ticket) {
        /* Serialize rollback with unbind and cancellation. Never reopen
         * their generation, or return to ACTIVE with an expired ticket. */
        live_busy_wait_t drain = {0};
        xiaotai_err_t err;
        do {
            live_lock_acquire();
            err = command_current_locked(op) ? gate.resume(op->rtc_gen, ticket)
                                             : XIAOTAI_OK;
            live_lock_release();
        } while (live_sess_busy_again(&drain, err, op, command_current));
        if (err && command_current(op)) {
            post_ai_io_fail(op->biz_gen, op->rtc_gen, "handoff_resume", err, true);
            return;
        }
    }
    post_ai_handoff_done(op->biz_gen, op->rtc_gen, reply_failed);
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
static void dial_call_worker(const live_ai_io_op_t *op)
{
    live_busy_wait_t wait = {0};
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
    if (!valid) {
        if (still_open_offline) {
            post_ai_handoff_target_done(op->wechat ? LIVE_AI_HANDOFF_WECHAT_CALL : LIVE_AI_HANDOFF_DEVICE_CALL,
                                        op->biz_gen, op->rtc_gen, op->online_gen, XIAOTAI_ERR_INVALID_STATE, "offline",
                                        NULL, NULL, NULL);
        }
        return;
    }
    char room[64] = {0};
    xiaotai_err_t err = XIAOTAI_ERR_NOT_SUPPORTED;
#if XIAOTAI_FEATURE_WECHAT
    if (op->wechat) {
        XIAOTAI_LOGI(LIVE_TAG, "wx dial gen=%llu %s", (unsigned long long)op->biz_gen,
                     op->video ? "video" : "audio");
        if (op->cs && op->cops.voip_cancel) {
            do {
                if (op->handoff.has_opaque_ref && op->cops.voip_call_by_ref) {
                    err = op->cops.voip_call_by_ref(op->cs, op->handoff.opaque_ref, op->dir, op->biz_gen);
                } else if (op->cops.voip_call) {
                    err = op->cops.voip_call(op->cs, &op->handoff.wechat_contact, op->dir, op->biz_gen);
                }
            } while (live_sess_busy_again(&wait, err, op, target_current));
            if (err == XIAOTAI_OK) record_voip_attempt(op);
        }
    }
#endif
#if CORE_DEVICE_CALL
    if (!op->wechat && op->cs && op->cops.call_request) {
        do {
            err = op->cops.call_request(op->cs, op->handoff.peer_id, op->video, room, sizeof room);
        } while (live_sess_busy_again(&wait, err, op, target_current));
    }
#endif
    post_ai_handoff_target_done(op->wechat ? LIVE_AI_HANDOFF_WECHAT_CALL : LIVE_AI_HANDOFF_DEVICE_CALL,
                                op->biz_gen, op->rtc_gen, op->online_gen, err, "dial", room, NULL, NULL);
}
#endif
#if XIAOTAI_FEATURE_ROOM
/* Recheck at every cloud boundary. A stale generation has no owner
 * result; an offline but still open room needs a terminal result. */
typedef enum { JOIN_CURRENT, JOIN_STALE, JOIN_OFFLINE, JOIN_CLOSED } join_status_t;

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

static void post_room_rejection(const live_ai_io_op_t *op, join_status_t status)
{
    if (status == JOIN_STALE) return;
    post_ai_handoff_target_done(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                XIAOTAI_ERR_INVALID_STATE, status == JOIN_CLOSED ? "closed" : "offline",
                                NULL, NULL, NULL);
}

static void join_room_worker(live_ai_io_op_t *op)
{
    live_busy_wait_t wait = {0};
    join_status_t status = check_room_target(op, NULL);
    if (status != JOIN_CURRENT) {
        xiaotai_live_wipe(op->handoff.room_password, sizeof op->handoff.room_password);
        post_room_rejection(op, status);
        return;
    }
    xiaotai_cloud_service_room room = {0};
    xiaotai_cloud_service_access acc = {0};
    const char *stage = "join";
    xiaotai_err_t err;
    do {
        err = (op->cs && op->cops.room_join)
                  ? op->cops.room_join(op->cs, op->handoff.room_code, op->handoff.room_password)
                  : XIAOTAI_ERR_NOT_SUPPORTED;
    } while (live_sess_busy_again(&wait, err, op, target_current));
    xiaotai_live_wipe(op->handoff.room_password, sizeof op->handoff.room_password);
    live_sess_room_log(stage, err);

    status = check_room_target(op, NULL);
    if (status != JOIN_CURRENT) {
        post_room_rejection(op, status);
        return;
    }

    if (err == XIAOTAI_OK) {
        stage = "assignment";
        do {
            err = (op->cs && op->cops.room_assignment) ? op->cops.room_assignment(op->cs, &room)
                                                       : XIAOTAI_ERR_NOT_SUPPORTED;
        } while (live_sess_busy_again(&wait, err, op, target_current));
        live_sess_room_log(stage, err);
    }
    if (err == XIAOTAI_OK && (!room.assigned || !room.id[0] || strcmp(room.code, op->handoff.room_code) != 0)) {
        err = XIAOTAI_ERR_INVALID_RESPONSE;
    }

    status = check_room_target(op, err == XIAOTAI_OK ? room.id : NULL);
    if (status != JOIN_CURRENT) {
        post_room_rejection(op, status);
        return;
    }

    if (err == XIAOTAI_OK) {
        xiaotai_cloud_service_link link = {.room = room};
        memcpy(link.session_id, op->handoff.room_session_id, sizeof link.session_id);
        stage = "token";
        do {
            err = (op->cs && op->cops.room_connect) ? op->cops.room_connect(op->cs, &link, &acc)
                                                    : XIAOTAI_ERR_NOT_SUPPORTED;
        } while (live_sess_busy_again(&wait, err, op, target_current));
        live_sess_room_log(stage, err);
    }

    status = check_room_target(op, NULL);
    if (status == JOIN_STALE) return;
    const bool valid = status == JOIN_CURRENT;
    post_ai_handoff_target_done(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                valid ? err : XIAOTAI_ERR_INVALID_STATE, valid ? stage : "offline", NULL, &room,
                                &acc.ref);
}
#endif

void live_sess_ai_exec_io_op(live_ai_io_op_t *op)
{
    if (!op) return;
    switch (op->kind) {
#if XIAOTAI_FEATURE_AI_TALK
    case LIVE_AI_IO_CONNECT:
        connect_ai_worker(op);
        break;
    case LIVE_AI_IO_HANDSHAKE:
        handshake_ai_worker(op);
        break;
    case LIVE_AI_IO_INTERRUPT:
    case LIVE_AI_IO_SEND_CMD:
        send_ai_command_worker(op);
        break;
    case LIVE_AI_IO_END_AND_STOP:
        end_ai_worker(op);
        break;
    case LIVE_AI_IO_TOOL_HANDOFF:
        reply_to_handoff_worker(op);
        break;
#endif
#if CORE_ANY_CALL
    case LIVE_CALL_DIAL:
        dial_call_worker(op);
        break;
#endif
#if XIAOTAI_FEATURE_ROOM
    case LIVE_AI_IO_HANDOFF_ROOM:
        join_room_worker(op);
        break;
#endif

    default:
        break;
    }
}
