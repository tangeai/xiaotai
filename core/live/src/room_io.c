// SPDX-License-Identifier: MIT
/* RTC commands, push-to-talk and bounded leave. */
#include "live_session_internal.h"

#include "xiaotai/port/log.h"

#if XIAOTAI_FEATURE_ROOM
static void room_left(void *ctx)
{
    live_lock_acquire();
    bool match = g_live.room.phase == ROOM_LEAVING && (uintptr_t)g_live.fg_rtc_gen == (uintptr_t)ctx;
    live_lock_release();
    if (match) (void)live_sess_teardown_fg_activity_owner();
}

static void room_wire_failed(void *ctx)
{
    live_lock_acquire();
    uint64_t rtc = g_live.fg_rtc_gen;
    live_lock_release();
    if ((uintptr_t)rtc == (uintptr_t)ctx) live_sess_fail_room_owner(rtc, "command", XIAOTAI_FAIL);
}

static bool room_wire_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    bool match = !g_live.ai.io_stopping &&
                 g_live.fg_rtc_gen == op->rtc_gen &&
                 live_snap_locked()->room.generation == op->biz_gen;
    live_lock_release();
    return match;
}

static bool room_command_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool leaving = g_live.room.phase == ROOM_LEAVING;
    live_lock_release();
    return !leaving && room_wire_current(op);
}

/* Presses made while this command waits do not queue more: it goes out with the
 * latest key state. */
static xiaotai_err_t room_send_mic(live_ai_io_op_t *op)
{
    live_lock_acquire();
    g_live.room.mic &= ~ROOM_MIC_QUEUED;
    op->request.speaking = live_snap_locked()->ptt != 0U;
    live_lock_release();
    const xiaotai_err_t e = op->cops.rtc_send ? op->cops.rtc_send(op->cs, &op->request) : XIAOTAI_ERR_NOT_SUPPORTED;
    if (e == XIAOTAI_ERR_BUSY) {
        live_lock_acquire();
        /* The room may have ended while the platform answered. */
        if (g_live.fg_rtc_gen == op->rtc_gen && live_snap_locked()->room.generation == op->biz_gen)
            g_live.room.mic |= ROOM_MIC_QUEUED;
        live_lock_release();
    }
    return e;
}

void live_sess_room_exec_io_op(live_ai_io_op_t *op)
{
    if (!op || !room_wire_current(op)) return;
    live_busy_wait_t wait = {0};
    xiaotai_err_t e = XIAOTAI_OK;
    do {
        if (op->request.action == XIAOTAI_CLOUD_SERVICE_RTC_SET_MIC)
            e = room_send_mic(op);
        else
            e = op->cops.rtc_send ? op->cops.rtc_send(op->cs, &op->request) : XIAOTAI_ERR_NOT_SUPPORTED;
    } while (live_sess_busy_again(&wait, e, op, room_command_current));
    if (op->kind == LIVE_ROOM_LEAVE) {
        if (room_wire_current(op)) (void)xiaotai_run(room_left, (void *)(uintptr_t)op->rtc_gen);
    } else if (e && (e == XIAOTAI_ERR_BUSY ? room_command_current(op) : room_wire_current(op))) {
        XIAOTAI_LOGW(LIVE_TAG, "room action=%u err=%d", (unsigned)op->request.action, (int)e);
        (void)xiaotai_run(room_wire_failed, (void *)(uintptr_t)op->rtc_gen);
    }
    if (!room_wire_current(op)) {
        live_sess_post_wire_drain_if_needed();
    }
}

static void room_command(uint64_t rtc, bool join)
{
    live_lock_acquire();
    if (g_live.fg_rtc_gen != rtc || (join && !live_view_room_step_locked(ROOM_SEND_JOIN))) {
        live_lock_release();
        return;
    }
    if (!join && (g_live.room.mic & ROOM_MIC_QUEUED)) {
        live_lock_release();
        return;
    }
    live_ai_io_op_t op = {.kind = LIVE_ROOM_COMMAND, .biz_gen = live_snap_locked()->room.generation,
                          .rtc_gen = rtc, .cs = g_live.cloud_session, .cops = g_live.cloud_ops};
    op.request.generation = rtc;
    if (join) {
        op.request.action = XIAOTAI_CLOUD_SERVICE_RTC_JOIN_ROOM;
        op.request.request_id = ROOM_JOIN_REQUEST;
    } else {
        op.request.action = XIAOTAI_CLOUD_SERVICE_RTC_SET_MIC;
        op.request.request_id = ++g_live.room.mic_request;
        g_live.room.mic = ROOM_MIC_PENDING | ROOM_MIC_QUEUED;
    }
    live_lock_release();
    const xiaotai_err_t e = live_sess_enqueue_ai_io(&op);
    if (e) live_sess_fail_room_owner(rtc, join ? "join" : "microphone", e);
}

void live_sess_room_ptt_action_owner(uint64_t generation, bool talk)
{
    const int64_t trigger = xiaotai_time_us();
    bool edge = false;
    bool match = false;
    uint64_t rtc_gen = 0U;
    const xiaotai_live_media_ops_t *mops = NULL;
    live_lock_acquire();
    if (g_live.room.phase != ROOM_LEAVING && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_ACTIVE &&
        live_snap_locked()->room.generation == generation) {
        match = true;
        edge = (live_snap_locked()->ptt != 0) != talk;
        rtc_gen = g_live.fg_rtc_gen;
        mops = live_media_ops();
    }
    live_lock_release();
    if (match && rtc_gen && mops && mops->set_capture) {
        xiaotai_media_status_t status = mops->set_capture(rtc_gen, talk);
        const int64_t gate = xiaotai_time_us();
        if (status != XIAOTAI_MEDIA_OK) {
            live_sess_fail_room_owner(rtc_gen, "capture", status);
            return;
        }
        live_lock_acquire();
        match = g_live.fg_rtc_gen == rtc_gen && g_live.room.phase == ROOM_ACTIVE &&
                live_snap_locked()->room.generation == generation;
        if (match) {
            live_view_set_ptt_locked(talk ? 1U : 0U);
            live_publish_locked();
        }
        live_lock_release();
        if (match && edge) {
            /* LISTEN is the local transition after capture has stopped. A
             * subsequent remote MIC_RESULT can still fail the session. */
            const int64_t done = talk ? gate : xiaotai_time_us();
            XIAOTAI_LOGI(LIVE_TAG, "room rtc_gen=%llu %s=%lld %s=%lld elapsed_us=%lld",
                         (unsigned long long)rtc_gen, talk ? "t_ptt_press" : "t_ptt_release",
                         (long long)trigger, talk ? "t_gate_open" : "t_listen_confirm",
                         (long long)done, (long long)(done - trigger));
        }
        if (match) room_command(rtc_gen, false);
    } else if (match) {
        live_sess_fail_room_owner(rtc_gen, "capture", XIAOTAI_ERR_NOT_SUPPORTED);
    } else {
        live_diag_count_stale();
    }
}

static void room_exit_action_owner(uint64_t generation, bool preserve_assignment)
{
    live_lock_acquire();
    if (g_live.room.phase == ROOM_LEAVING || live_snap_locked()->room.state == XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->room.generation != generation) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    g_live.room.exit_policy = preserve_assignment ? ROOM_KEEP_ASSIGNMENT : ROOM_RELEASE_ASSIGNMENT;
    if (live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING) {
        live_lock_release();
        (void)live_sess_teardown_fg_activity_owner();
        return;
    }
    /* Close the uplink now. Send the notification on the same worker
     * as PTT and bound the wait even if the completion cannot be queued. */
    if (!live_view_room_step_locked(ROOM_EXIT)) {
        live_lock_release();
        return;
    }
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    live_ai_io_op_t op = {.kind = LIVE_ROOM_LEAVE, .biz_gen = generation, .rtc_gen = g_live.fg_rtc_gen,
                          .cs = g_live.cloud_session, .cops = g_live.cloud_ops};
    op.request.generation = op.rtc_gen;
    op.request.action = XIAOTAI_CLOUD_SERVICE_RTC_LEAVE_ROOM;
    live_lock_release();
    const xiaotai_media_status_t status = mops->set_capture ? mops->set_capture(op.rtc_gen, false)
                                                          : XIAOTAI_MEDIA_UNSUPPORTED;
    if (status != XIAOTAI_MEDIA_OK) {
        live_sess_fail_room_owner(op.rtc_gen, "capture", status);
        return;
    }
    live_lock_acquire();
    if (g_live.fg_rtc_gen != op.rtc_gen || g_live.room.phase != ROOM_LEAVING ||
        live_snap_locked()->room.generation != generation) {
        live_lock_release();
        return;
    }
    live_view_set_ptt_locked(0);
    live_publish_locked();
    live_lock_release();
    void *ctx = (void *)(uintptr_t)op.rtc_gen;
    uint32_t tid;
    if (xiaotai_timer_start(500, room_left, ctx, &tid)) {
        room_left(ctx);
        return;
    }
    live_lock_acquire();
    g_live.room.timer_id = tid;
    live_lock_release();
    if (live_sess_enqueue_ai_io(&op)) room_left(ctx);
}

void live_sess_room_leave_action_owner(uint64_t generation)
{
    room_exit_action_owner(generation, false);
}

void live_sess_room_disconnect_action_owner(uint64_t generation)
{
    room_exit_action_owner(generation, true);
}

bool live_sess_room_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!(live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE &&
          g_live.fg_rtc_gen != 0U &&
          g_live.fg_rtc_gen == ev->generation)) {
        return false;
    }
    const bool ready = g_live.fg_has_access && g_live.room.phase == ROOM_CONNECTING;
    const xiaotai_cloud_service_access_ref ref = g_live.fg_access_ref;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    live_lock_release();
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY && ready && cs && cops.rtc_connect) {
        xiaotai_err_t err = live_sess_busy_can_run(LIVE_BUSY_CONNECT, ev->generation)
            ? cops.rtc_connect(cs, ev->generation, ref) : XIAOTAI_ERR_INVALID_STATE;
        if (live_sess_busy_later_owner(LIVE_BUSY_CONNECT, ev->generation, err)) return true;
        if (err) live_sess_fail_room_owner(ev->generation, "rtc", err);
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
        room_command(ev->generation, true);
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED || ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
        live_sess_fail_room_owner(ev->generation, "rtc", ev->result ? ev->result : XIAOTAI_FAIL);
    }
    return true;
}
#endif
