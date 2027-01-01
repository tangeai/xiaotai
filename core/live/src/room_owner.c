// SPDX-License-Identifier: MIT
/* Live owns the lock, session generations, timers and shared resources.
 * Each transaction below ends before the domain calls a service. */
#include "live_session_internal.h"

#include <string.h>
#include "xiaotai/port/log.h"

void live_sess_cancel_room_timer_locked(void)
{
    if (g_live.room_timer.timer_id) xiaotai_timer_cancel(g_live.room_timer.timer_id);
    g_live.room_timer.timer_id = 0;
    g_live.room_timer.deadline_us = 0;
}

bool live_sess_has_pending_room_drain_locked(void)
{
    return g_live.room.drain != 0U;
}

static room_cloud_t cloud_locked(void)
{
    const xiaotai_live_cloud_ops_t *ops = &g_live.cloud_ops;
    return (room_cloud_t){
        .cs = g_live.cloud_session,
        .ops = {
            .room_join = ops->room_join, .room_assignment = ops->room_assignment,
            .room_create = ops->room_create, .room_connect = ops->room_connect,
            .room_presence = ops->room_presence, .room_leave = ops->room_leave,
            .rtc_start = ops->rtc_start, .rtc_connect = ops->rtc_connect,
            .room_member_read = ops->room_member_read,
        },
    };
}

static void snapshot_drain(room_drain_t *out)
{
    live_lock_acquire();
    out->pending = g_live.room.drain;
    if (out->pending) {
        out->link = g_live.room.drain_link;
        out->cloud = cloud_locked();
        out->available = g_live.has_cloud_ops && out->cloud.cs;
    }
    live_lock_release();
}

static bool finish_drain(const room_drain_t *snapshot, uint8_t busy)
{
    live_lock_acquire();
    const bool applied = room_finish_drain(&g_live.room, snapshot, busy);
    const bool retry = applied && g_live.room.drain && busy;
    if (applied && !g_live.room.drain && xiaotai_on_owner()) live_sess_cancel_rtc_drain_timer_if_idle_locked();
    live_lock_release();
    return retry;
}

const room_cleanup_ops_t room_cleanup = {
    .snapshot = snapshot_drain, .finish = finish_drain, .copy = live_copy_utf8,
};

void live_sess_clear_room_private_locked(void)
{
    live_sess_cancel_room_timer_locked();
    room_clear(&g_live.room);
    g_live.ai.handoff_target_pending_room_id[0] = '\0';
    live_view_clear_room_code_locked();
    live_view_clear_talker_locked();
    live_view_clear_room_metrics_locked();
}

bool live_sess_room_id_closed_during_join_locked(uint64_t rtc_gen, const char *room_id)
{
    return rtc_gen && g_live.room.closed_during_join_gen == rtc_gen && room_closed(&g_live.room, room_id);
}

bool live_sess_record_room_closed_if_inflight_locked(const char *room_id, bool *out_teardown_now)
{
    if (out_teardown_now) *out_teardown_now = false;
    if (!room_id || !room_id[0]) return false;
    if (live_snap_locked()->room.state != XIAOTAI_UI_SESSION_CONNECTING || g_live.room.active.id[0] != '\0' ||
        g_live.fg_rtc_gen == 0U || g_live.ai.target == AI_EMPTY) {
        return false;
    }
    const char *pending = g_live.ai.handoff_target_pending_room_id;
    if (!pending[0] && g_live.room.closed_during_join_gen != g_live.fg_rtc_gen) {
        g_live.room.closed_during_join_gen = g_live.fg_rtc_gen;
        g_live.room.closed_during_join_count = 0U;
        memset(g_live.room.closed_during_join, 0, sizeof g_live.room.closed_during_join);
    }
    return room_record_close(&g_live.room, room_id, pending, out_teardown_now);
}

void live_sess_fail_room_owner(uint64_t rtc, const char *stage, int err)
{
    live_lock_acquire();
    bool match = rtc && g_live.fg_rtc_gen == rtc && live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE;
    if (match) {
        live_view_count_last_failures_locked();
    }
    live_lock_release();
    if (match) {
        live_sess_room_log(stage, err);
        (void)live_sess_teardown_fg_activity_owner();
    }
}

void live_sess_room_timeout(void *ctx)
{
    live_lock_acquire();
    uint64_t rtc = g_live.fg_rtc_gen;
    bool match = g_live.room_timer.timer_id && (uintptr_t)rtc == (uintptr_t)ctx;
    if (match) g_live.room_timer.timer_id = 0;
    live_lock_release();
    if (match) live_sess_fail_room_owner(rtc, "handshake", XIAOTAI_ERR_TIMEOUT);
}

#if XIAOTAI_FEATURE_ROOM
static void teardown(void) { (void)live_sess_teardown_fg_activity_owner(); }

static void media_snapshot(room_media_t *out)
{
    live_lock_acquire();
    out->media = live_media_ops();
    out->cloud = cloud_locked();
    out->link = (xiaotai_cloud_service_link){.room = g_live.room.active};
    memcpy(out->link.session_id, g_live.room.session_id, sizeof out->link.session_id);
    live_lock_release();
}

static void prepared(uint64_t rtc)
{
    live_lock_acquire();
    g_live.media_gen = rtc;
    live_lock_release();
}

static xiaotai_err_t ready(uint64_t rtc_gen, xiaotai_err_t err)
{
    live_lock_acquire();
    if (g_live.fg_rtc_gen == rtc_gen && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING) {
        if (live_sess_deadline_expired(g_live.room_timer.deadline_us)) err = XIAOTAI_ERR_TIMEOUT;
        if (!err && !g_live.ai.io_stopping && live_view_room_step_locked(ROOM_MEDIA_READY)) {
            live_sess_cancel_room_timer_locked();
            g_live.room.start_us = xiaotai_time_us();
            live_publish_locked();
        }
    }
    live_lock_release();
    return err;
}

static bool active_locked(uint64_t rtc)
{
    return rtc == g_live.fg_rtc_gen && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_ACTIVE &&
           g_live.room.phase != ROOM_LEAVING && !g_live.ai.io_stopping;
}

static bool members(uint64_t rtc, room_cloud_t *out)
{
    live_lock_acquire();
    const bool active = active_locked(rtc);
    if (active) *out = cloud_locked();
    live_lock_release();
    return active;
}

static xiaotai_ui_room_member_t *replace_members(uint64_t rtc, xiaotai_ui_room_member_t *next, uint16_t count)
{
    live_lock_acquire();
    if (active_locked(rtc)) {
        xiaotai_ui_room_member_t *old = g_live.room.members;
        g_live.room.members = next;
        next = old;
        g_live.room.member_count = count;
        live_view_set_room_members_locked(count);
        live_publish_locked();
    }
    live_lock_release();
    return next;
}

static room_ack_t take_signal(const xiaotai_cloud_service_rtc_signal *ev, bool *expired)
{
    live_lock_acquire();
    room_ack_t ack = ROOM_NO_SIGNAL;
    if (!g_live.ai.io_stopping && g_live.fg_rtc_gen == ev->generation) {
        ack = room_acknowledge(&g_live.room, ev);
        if (ack != ROOM_NO_SIGNAL) ++g_sess.view_depth;
        *expired = ack == ROOM_JOIN_ACK && live_sess_deadline_expired(g_live.room_timer.deadline_us);
    }
    live_lock_release();
    return ack;
}

static void leave_view(void)
{
    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
}

static bool can_run(bool reading, uint64_t rtc)
{
    return live_sess_busy_can_run(reading ? LIVE_BUSY_MEMBERS : LIVE_BUSY_CONNECT, rtc);
}

static bool later(bool reading, uint64_t rtc, xiaotai_err_t err)
{
    return live_sess_busy_later_owner(reading ? LIVE_BUSY_MEMBERS : LIVE_BUSY_CONNECT, rtc, err);
}

const room_session_ops_t room_session = {
    .take = take_signal, .leave_view = leave_view, .snapshot = media_snapshot,
    .ring_stop = live_ring_stop_owner, .ring_start = live_ring_start_owner, .prepared = prepared,
    .pump = live_sess_start_pump_for_gen, .ready = ready, .members = members, .replace = replace_members,
    .can_run = can_run, .later = later, .fail = live_sess_fail_room_owner, .teardown = teardown,
};

static void failure_locked(uint8_t error)
{
    live_view_count_last_failures_locked();
    live_view_set_room_error_locked(error);
    live_publish_locked();
}

static void failure(uint8_t error)
{
    live_lock_acquire();
    failure_locked(error);
    live_lock_release();
}

/* Before requesting a lease, a view can still yield. Once granted, recheck
 * that its asynchronous close has actually completed. */
static bool admit(room_start_t *start, room_login_t *login)
{
    live_lock_acquire();
    const xiaotai_ui_snapshot_t *snap = live_snap_locked();
    if (g_live.ai.io_stopping || live_sess_system_busy_locked() ||
        snap->room.state != XIAOTAI_UI_SESSION_IDLE || snap->ai.state != XIAOTAI_UI_SESSION_IDLE ||
        (login ? (snap->view.state != XIAOTAI_UI_SESSION_IDLE || view_is_standby(g_live.view.role) ||
                  g_live.view.close != VIEW_OPEN) : (g_live.pending_fg.lease.active || g_live.call.pending_dial.active)) ||
        (snap->call.state != XIAOTAI_UI_CALL_IDLE && snap->call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        return false;
    }
    const room_cloud_t cloud = cloud_locked();
    if (!g_live.has_cloud_ops || !cloud.cs || !room_cloud_ready(start, &cloud.ops)) {
        failure_locked(XIAOTAI_UI_ROOM_ERR_NETWORK);
        live_lock_release();
        live_sess_room_log("assignment", XIAOTAI_ERR_INVALID_STATE);
        return false;
    }
    if (login) {
        login->cloud = cloud;
        login->online = g_live.online_gen;
        login->timeout = g_live.config.answer_timeout_ms < 10000U ? g_live.config.answer_timeout_ms : 10000U;
    } else {
        start->gen = live_alloc_gen_locked();
    }
    live_lock_release();
    return true;
}

static void release(void) { live_sess_lease_release_owner(&g_live.fg_lease); }

static void grant(const room_start_t *start, xiaotai_lease_key_t key, uint32_t mask, bool granted, bool save)
{
    const live_lease_t lease = {.key = key, .mask = mask, .active = true, .granted = granted};
    live_lock_acquire();
    if (granted) {
        g_live.fg_lease = lease;
        g_live.fg_lease_draining_rtc_gen = 0U;
    } else {
        g_live.pending_fg = (live_pending_fg_t){
            .kind = LIVE_PENDING_FG_ROOM, .lease = lease, .biz_gen = start->gen,
            .room_has_invite = save, .room_allow_create = start->mode == LIVE_ROOM_START_ASSIGNED_OR_CREATE,
            .room_mode = start->mode,
        };
        if (save) g_live.pending_fg.room_invite = *start->invite;
        live_publish_locked();
    }
    live_lock_release();
}

static bool resume(uint64_t online, xiaotai_cloud_service_room *room)
{
    live_lock_acquire();
    *room = g_live.call.resume_room;
    const bool current = room->assigned && room->version == g_live.room.assignment_version &&
                         online == g_live.call.resume_online && online == g_live.online_gen && g_live.cloud_online;
    live_clear_resume_locked();
    live_lock_release();
    return current;
}

static void unassigned(uint64_t online, int64_t version)
{
    live_lock_acquire();
    if (online == g_live.online_gen && !g_live.ai.io_stopping &&
        live_snap_locked()->room.state == XIAOTAI_UI_SESSION_IDLE) {
        const int64_t ver = version ? version : g_live.room.assignment_version;
        if (ver >= g_live.room.assignment_version) {
            g_live.room.assignment_version = ver;
            live_view_clear_room_code_locked();
        }
    }
    live_lock_release();
}

static uint64_t commit(uint64_t gen, uint64_t online, room_selection_t *selection, const char session_id[33])
{
    const bool created_locally = selection->origin == ROOM_LOCAL || selection->origin == ROOM_LOCAL_PROTECTED;
    const bool has_password = selection->origin == ROOM_REMOTE_PROTECTED || selection->origin == ROOM_LOCAL_PROTECTED;
    live_lock_acquire();
    if (online != g_live.online_gen || selection->room.version < g_live.room.assignment_version || g_live.ai.io_stopping ||
        !live_view_room_step_locked(ROOM_START)) {
        live_lock_release();
        return 0;
    }
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_rtc_started = false;
    room_store_selection(&g_live.room, selection, online, session_id);
    live_view_set_room_generation_locked(gen);
    live_view_set_room_elapsed_s_locked(0U);
    live_view_set_room_error_locked(XIAOTAI_UI_ROOM_ERR_NONE);
    live_view_set_room_has_password_locked(has_password ? 1U : 0U);
    live_view_set_room_created_locally_locked(created_locally ? 1U : 0U);
    live_view_set_room_code_locked(selection->room.code);
    xiaotai_live_wipe(selection->password, sizeof selection->password);
    live_publish_locked();
    live_lock_release();
    return rtc_gen;
}

static xiaotai_err_t arm(uint64_t rtc_gen, uint32_t timeout, xiaotai_cloud_service_access_ref ref)
{
    uint32_t tid;
    xiaotai_err_t err = xiaotai_timer_start(timeout, live_sess_room_timeout, (void *)(uintptr_t)rtc_gen, &tid);
    if (err) return err;
    live_lock_acquire();
    g_live.room_timer.timer_id = tid;
    g_live.room_timer.deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
    g_live.fg_access_ref = ref;
    g_live.fg_has_access = true;
    g_live.fg_rtc_started = true;
    live_lock_release();
    (void)live_sess_recheck_draining_rtc_owner();
    return XIAOTAI_OK;
}

static void started(uint64_t rtc_gen)
{
    live_lock_acquire();
    live_sess_clear_older_draining_locked(rtc_gen);
    live_lock_release();
}

static uint64_t login_snapshot(room_cloud_t *cloud)
{
    live_lock_acquire();
    const uint64_t online = g_live.online_gen;
    *cloud = cloud_locked();
    live_lock_release();
    return online;
}

static void sync_assignment(uint64_t online, int64_t version, xiaotai_cloud_service_room room)
{
    live_lock_acquire();
    if (!room.assigned && !room.version)
        room.version = version ? version : g_live.room.assignment_version;
    if (online == g_live.online_gen && !g_live.ai.io_stopping &&
        room.version >= version && room.version >= g_live.room.assignment_version) {
        g_live.room.assignment_version = room.version;
        if (live_snap_locked()->room.state == XIAOTAI_UI_SESSION_IDLE) {
            live_view_set_room_code_locked(room.assigned ? room.code : "");
            live_publish_locked();
        }
    }
    live_lock_release();
}

static room_update_t signal_update(const xiaotai_cloud_service_room_signal *sig)
{
    live_lock_acquire();
    const room_signal_context_t context = {
        .online = sig->online_generation == g_live.online_gen,
        .same_login = sig->online_generation == g_live.room.online,
        .can_resume = sig->online_generation == g_live.call.resume_online,
        .resume_id = g_live.call.resume_room.id, .resume_version = g_live.call.resume_room.version,
    };
    const room_update_t update = room_signal_update(&g_live.room, sig, context);
    live_lock_release();
    return update;
}

const room_join_ops_t room_join_owner = {
    .admit = admit, .failure = failure, .retry_drain = live_sess_arm_drain_retry_owner,
    .release = release, .reject = live_start_rejected_owner, .grant = grant, .resume = resume,
    .unassigned = unassigned, .session_id = live_sess_format_session_id, .commit = commit,
    .arm = arm, .started = started, .login = login_snapshot, .sync = sync_assignment,
    .enter = live_sess_enter_operation, .signal = signal_update, .leave = live_sess_leave_operation,
    .clear_code = live_view_clear_room_code_locked, .clear_resume = live_clear_resume_locked,
    .record_close = live_sess_record_room_closed_if_inflight_locked, .publish = live_publish_locked,
    .lease_timeout_us = LIVE_LEASE_HANDOFF_TIMEOUT_US,
};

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

static bool room_wire_current_locked(const live_ai_io_op_t *op)
{
    return !g_live.ai.io_stopping &&
           g_live.fg_rtc_gen == op->rtc_gen &&
           live_snap_locked()->room.generation == op->biz_gen;
}

static bool room_wire_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool match = room_wire_current_locked(op);
    live_lock_release();
    return match;
}

static bool room_command_current_locked(const live_ai_io_op_t *op)
{
    return g_live.room.phase != ROOM_LEAVING && room_wire_current_locked(op);
}

static bool room_command_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool match = room_command_current_locked(op);
    live_lock_release();
    return match;
}

struct room_retry {
    const live_ai_io_op_t *op;
    live_busy_wait_t wait;
};

void live_sess_run_room_worker(live_ai_io_op_t *op)
{
    room_retry_t retry = {.op = op};
    const room_work_t work = {
        .retry = &retry, .cs = op->cs, .rtc_send = op->cops.rtc_send,
        .request = &op->request, .leaving = op->kind == LIVE_ROOM_LEAVE,
    };
    live_sess_room_exec_io_op(&work);
}

static bool current(const room_retry_t *retry) { return room_wire_current(retry->op); }

static bool speaking(void)
{
    live_lock_acquire();
    g_live.room.mic &= ~ROOM_MIC_QUEUED;
    const bool talk = live_snap_locked()->ptt != 0U;
    live_lock_release();
    return talk;
}

static void requeue(const room_retry_t *retry)
{
    const live_ai_io_op_t *op = retry->op;
    live_lock_acquire();
    /* The room may have ended while the platform answered. */
    if (g_live.fg_rtc_gen == op->rtc_gen && live_snap_locked()->room.generation == op->biz_gen)
        g_live.room.mic |= ROOM_MIC_QUEUED;
    live_lock_release();
}

static bool again(room_retry_t *retry, xiaotai_err_t err)
{
    return live_sess_busy_again(&retry->wait, err, retry->op, room_command_current);
}

static void post_left(const room_retry_t *retry)
{
    (void)live_sess_post_until(room_left, (void *)(uintptr_t)retry->op->rtc_gen, 0,
                               room_wire_current_locked, retry->op);
}

static bool keep(const room_retry_t *retry, bool busy, int64_t *deadline)
{
    live_lock_acquire();
    const bool match = (busy ? room_command_current_locked : room_wire_current_locked)(retry->op);
    *deadline = g_live.room_timer.deadline_us;
    live_lock_release();
    return match;
}

static void post_failure(const room_retry_t *retry, bool busy, int64_t deadline)
{
    (void)live_sess_post_until(room_wire_failed, (void *)(uintptr_t)retry->op->rtc_gen, deadline,
                               busy ? room_command_current_locked : room_wire_current_locked, retry->op);
}

static xiaotai_err_t command(uint64_t rtc, bool join)
{
    live_lock_acquire();
    if (g_live.fg_rtc_gen != rtc || (join && !live_view_room_step_locked(ROOM_SEND_JOIN))) {
        live_lock_release();
        return XIAOTAI_OK;
    }
    live_ai_io_op_t op = {.kind = LIVE_ROOM_COMMAND, .biz_gen = live_snap_locked()->room.generation,
                          .rtc_gen = rtc, .cs = g_live.cloud_session, .cops = g_live.cloud_ops};
    op.request.generation = rtc;
    const bool queued = room_prepare_command(&g_live.room, &op.request, join);
    live_lock_release();
    return queued ? live_sess_enqueue_ai_io(&op) : XIAOTAI_OK;
}

static bool capture(uint64_t generation, room_capture_t *out)
{
    live_lock_acquire();
    const bool match = g_live.room.phase != ROOM_LEAVING && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_ACTIVE &&
                       live_snap_locked()->room.generation == generation;
    if (match) *out = (room_capture_t){.rtc = g_live.fg_rtc_gen, .media = live_media_ops()};
    live_lock_release();
    return match;
}

static bool captured(uint64_t generation, uint64_t rtc, live_room_phase_t phase, bool talk)
{
    live_lock_acquire();
    const bool match = g_live.fg_rtc_gen == rtc && g_live.room.phase == phase &&
                       live_snap_locked()->room.generation == generation;
    if (match) {
        live_view_set_ptt_locked(talk ? 1U : 0U);
        live_publish_locked();
    }
    live_lock_release();
    return match;
}

static room_action_t start_exit(uint64_t generation, live_room_exit_t policy, uint32_t timeout)
{
    live_lock_acquire();
    if (g_live.room.phase == ROOM_LEAVING || live_snap_locked()->room.state == XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->room.generation != generation) {
        live_lock_release();
        return ROOM_STALE;
    }
    g_live.room.exit_policy = policy;
    if (live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING) {
        live_lock_release();
        return ROOM_CANCEL;
    }
    if (!live_view_room_step_locked(ROOM_EXIT)) {
        live_lock_release();
        return ROOM_REJECTED;
    }
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    live_ai_io_op_t op = {.kind = LIVE_ROOM_LEAVE, .biz_gen = generation, .rtc_gen = g_live.fg_rtc_gen,
                          .cs = g_live.cloud_session, .cops = g_live.cloud_ops};
    op.request.generation = op.rtc_gen;
    op.request.action = XIAOTAI_CLOUD_SERVICE_RTC_LEAVE_ROOM;
    live_lock_release();
    const room_capture_t snapshot = {.rtc = op.rtc_gen, .media = mops};
    if (!room_stop_capture(generation, &snapshot)) return ROOM_REJECTED;
    void *ctx = (void *)(uintptr_t)op.rtc_gen;
    uint32_t tid;
    if (xiaotai_timer_start(timeout, room_left, ctx, &tid)) {
        room_left(ctx);
        return ROOM_CAPTURE;
    }
    live_lock_acquire();
    g_live.room_timer.timer_id = tid;
    live_lock_release();
    if (live_sess_enqueue_ai_io(&op)) room_left(ctx);
    return ROOM_CAPTURE;
}

static bool take_event(uint64_t rtc, room_event_t *event)
{
    if (live_snap_locked()->room.state == XIAOTAI_UI_SESSION_IDLE || !rtc || g_live.fg_rtc_gen != rtc) return false;
    event->ready = g_live.fg_has_access && g_live.room.phase == ROOM_CONNECTING;
    event->ref = g_live.fg_access_ref;
    event->cloud = cloud_locked();
    live_lock_release();
    return true;
}

const room_io_ops_t room_io = {
    .current = current, .speaking = speaking, .requeue = requeue, .again = again,
    .post_left = post_left, .keep = keep, .post_failure = post_failure,
    .drain = live_sess_post_wire_drain_if_needed, .command = command, .capture = capture,
    .captured = captured, .exit = start_exit, .stale = live_diag_count_stale, .take_event = take_event,
};
#endif
