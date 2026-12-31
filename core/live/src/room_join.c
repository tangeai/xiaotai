// SPDX-License-Identifier: MIT
/* Assignment, lease acquisition, creation and join. */
#include "live_session_internal.h"

#include <string.h>

#if XIAOTAI_FEATURE_ROOM
static void generate_room_password(uint64_t gen, char out[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U])
{
    uint64_t x = (uint64_t)xiaotai_time_us() ^ (gen * UINT64_C(0x9E3779B97F4A7C15));
    x ^= x >> 30;
    x *= UINT64_C(0xBF58476D1CE4E5B9);
    x ^= x >> 27;
    const unsigned v = (unsigned)(x % 10000U);
    out[0] = (char)('0' + ((v / 1000U) % 10U));
    out[1] = (char)('0' + ((v / 100U) % 10U));
    out[2] = (char)('0' + ((v / 10U) % 10U));
    out[3] = (char)('0' + (v % 10U));
    out[4] = '\0';
}

static uint8_t map_room_error(xiaotai_err_t err, const char *stage)
{
    if (err == XIAOTAI_OK) return XIAOTAI_UI_ROOM_ERR_NONE;
    if (err == XIAOTAI_ERR_NOT_FOUND) return XIAOTAI_UI_ROOM_ERR_NOT_FOUND;
    if (err == XIAOTAI_ERR_BUSY) return XIAOTAI_UI_ROOM_ERR_FULL;
    if (err == XIAOTAI_ERR_NOT_ALLOWED) return XIAOTAI_UI_ROOM_ERR_WRONG_PASSWORD;
    if (err == XIAOTAI_ERR_INVALID_ARG && stage && strcmp(stage, "join") == 0) {
        return XIAOTAI_UI_ROOM_ERR_WRONG_PASSWORD;
    }
    if (stage && strcmp(stage, "closed") == 0) return XIAOTAI_UI_ROOM_ERR_CLOSED;
    return XIAOTAI_UI_ROOM_ERR_NETWORK;
}

typedef enum { ROOM_REMOTE, ROOM_REMOTE_PROTECTED, ROOM_LOCAL, ROOM_LOCAL_PROTECTED } room_origin_t;

typedef struct {
    xiaotai_cloud_service_room room;
    room_origin_t origin;
    char password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];
    const char *stage;
} room_selection_t;

/* Resolve the assignment before committing any session state. An explicit
 * invite must match exactly and never falls back to creating a room. */
static xiaotai_err_t select_room_owner(xiaotai_cloud_service_session *cs, const xiaotai_live_cloud_ops_t *ops,
                                       uint64_t gen, uint64_t online, live_room_start_mode_t mode,
                                       const char *code, const char *password, room_selection_t *out)
{
    xiaotai_cloud_service_room *room = &out->room;
    const bool invite = mode == LIVE_ROOM_START_INVITE && code && code[0];
    xiaotai_err_t err;
    if (mode == LIVE_ROOM_START_RESUME) {
        out->stage = "resume";
        live_lock_acquire();
        *room = g_live.call.resume_room;
        const bool current = room->assigned && room->version == g_live.room.assignment_version &&
                             online == g_live.call.resume_online && online == g_live.online_gen && g_live.cloud_online;
        live_clear_resume_locked();
        live_lock_release();
        return current ? XIAOTAI_OK : XIAOTAI_ERR_NOT_FOUND;
    }
    if (invite) {
        out->origin = password && password[0] ? ROOM_REMOTE_PROTECTED : ROOM_REMOTE;
        out->stage = "join";
        err = ops->room_join(cs, code, password ? password : "");
        live_sess_room_log(out->stage, err);
        if (err) return err;
    } else {
        if (mode != LIVE_ROOM_START_CREATE_OPEN && mode != LIVE_ROOM_START_CREATE_PROTECTED) {
            out->stage = "assignment";
            err = ops->room_assignment(cs, room);
            live_sess_room_log(out->stage, err);
            if (err) return err;
            if (room->assigned) return room->id[0] && room->code[0] ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_RESPONSE;
            if (mode != LIVE_ROOM_START_ASSIGNED_OR_CREATE) {
                live_lock_acquire();
                if (online == g_live.online_gen && !g_live.ai.io_stopping &&
                    live_snap_locked()->room.state == XIAOTAI_UI_SESSION_IDLE) {
                    const int64_t ver = room->version ? room->version : g_live.room.assignment_version;
                    if (ver >= g_live.room.assignment_version) {
                        g_live.room.assignment_version = ver;
                        live_view_clear_room_code_locked();
                    }
                }
                live_lock_release();
                return XIAOTAI_ERR_NOT_FOUND;
            }
            if (!ops->room_create) return XIAOTAI_ERR_INVALID_STATE;
        }
        out->origin = ROOM_LOCAL;
        if (mode != LIVE_ROOM_START_CREATE_OPEN) {
            out->origin = ROOM_LOCAL_PROTECTED;
            if (mode == LIVE_ROOM_START_CREATE_PROTECTED && password && password[0])
                memcpy(out->password, password, XIAOTAI_UI_ROOM_PASSWORD_DIGITS);
            else
                generate_room_password(gen, out->password);
        }
        out->stage = "create";
        err = ops->room_create(cs, out->password);
        live_sess_room_log(out->stage, err);
        if (err) return err;
    }
    out->stage = "assignment";
    err = ops->room_assignment(cs, room);
    live_sess_room_log(out->stage, err);
    if (err) return err;
    if (!room->assigned || !room->id[0] || !room->code[0] || (invite && strcmp(room->code, code)))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    return XIAOTAI_OK;
}

static void room_join_with_lease_owner(uint64_t gen, const char *join_code, const char *join_password,
                                       live_room_start_mode_t mode)
{
    const bool explicit_join = mode == LIVE_ROOM_START_INVITE && join_code != NULL && join_code[0] != '\0';
    const bool create_open = mode == LIVE_ROOM_START_CREATE_OPEN;
    const bool create_protected = mode == LIVE_ROOM_START_CREATE_PROTECTED;
    live_lock_acquire();
    if (g_live.ai.io_stopping || live_sess_system_busy_locked() ||
        live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || view_is_standby(g_live.view.role) ||
        g_live.view.close != VIEW_OPEN ||
        (live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE && live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    const bool need_create_op = create_open || create_protected;
    const bool cloud_ready = has_cloud && cops.room_assignment != NULL &&
                             cops.room_connect != NULL && cops.rtc_start != NULL &&
                             (!explicit_join || cops.room_join != NULL) &&
                             (!need_create_op || cops.room_create != NULL);
    if (!cloud_ready) {
        live_view_count_last_failures_locked();
        live_view_set_room_error_locked(XIAOTAI_UI_ROOM_ERR_NETWORK);
        live_publish_locked();
        live_lock_release();
        live_sess_room_log("assignment", XIAOTAI_ERR_INVALID_STATE);
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }
    const uint64_t online = g_live.online_gen;
    const uint32_t timeout = g_live.config.answer_timeout_ms < 10000U ? g_live.config.answer_timeout_ms : 10000U;
    live_lock_release();

    if (live_sess_flush_pending_room_drain() == XIAOTAI_ERR_BUSY) {
        live_lock_acquire();
        live_view_count_last_failures_locked();
        live_view_set_room_error_locked(XIAOTAI_UI_ROOM_ERR_NETWORK);
        live_publish_locked();
        live_lock_release();
        live_sess_arm_drain_retry_owner();
        live_sess_room_log("drain", XIAOTAI_ERR_BUSY);
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }

    room_selection_t selection = {0};
    xiaotai_err_t err = select_room_owner(cs, &cops, gen, online, mode, join_code, join_password, &selection);
    const char *stage = selection.stage;
    if (err != XIAOTAI_OK) {
        live_sess_room_log(stage, err);
        live_lock_acquire();
        live_view_count_last_failures_locked();
        live_view_set_room_error_locked(map_room_error(err, stage));
        live_publish_locked();
        live_lock_release();
        xiaotai_live_wipe(selection.password, sizeof selection.password);
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }

    const bool created_locally = selection.origin == ROOM_LOCAL || selection.origin == ROOM_LOCAL_PROTECTED;
    const bool has_password = selection.origin == ROOM_REMOTE_PROTECTED || selection.origin == ROOM_LOCAL_PROTECTED;
    xiaotai_cloud_service_link link = {.room = selection.room};
    live_sess_format_session_id(gen, link.session_id);

    live_lock_acquire();
    if (online != g_live.online_gen || selection.room.version < g_live.room.assignment_version || g_live.ai.io_stopping ||
        !live_view_room_step_locked(ROOM_START)) {
        live_lock_release();
        xiaotai_live_wipe(selection.password, sizeof selection.password);
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_rtc_started = false;
    g_live.room.mic_request = ROOM_JOIN_REQUEST;
    g_live.room.exit_policy = ROOM_RELEASE_ASSIGNMENT;
    live_view_set_room_generation_locked(gen);
    live_view_set_room_elapsed_s_locked(0U);
    live_view_set_room_error_locked(XIAOTAI_UI_ROOM_ERR_NONE);
    live_view_set_room_has_password_locked(has_password ? 1U : 0U);
    live_view_set_room_created_locally_locked(created_locally ? 1U : 0U);
    g_live.room.active = selection.room;
    g_live.room.online = g_live.online_gen;
    g_live.room.assignment_version = selection.room.version;
    memcpy(g_live.room.session_id, link.session_id, sizeof g_live.room.session_id);
    live_view_set_room_code_locked(selection.room.code);
    if (created_locally && has_password) {
        memcpy(g_live.room.local_password, selection.password, sizeof g_live.room.local_password);
    } else {
        xiaotai_live_wipe(g_live.room.local_password, sizeof g_live.room.local_password);
    }
    xiaotai_live_wipe(selection.password, sizeof selection.password);
    live_publish_locked();
    live_lock_release();

    xiaotai_cloud_service_access acc = {0};
    xiaotai_err_t cerr = cops.room_connect(cs, &link, &acc);
    live_sess_room_log("token", cerr);
    if (cerr) {
        live_sess_fail_room_owner(rtc_gen, "token", cerr);
        return;
    }
    uint32_t tid;
    cerr = xiaotai_timer_start(timeout, live_sess_room_timeout, (void *)(uintptr_t)rtc_gen, &tid);
    if (cerr) {
        live_sess_fail_room_owner(rtc_gen, "timer", cerr);
        return;
    }
    live_lock_acquire();
    g_live.room.timer_id = tid;
    g_live.room.deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
    g_live.fg_access_ref = acc.ref;
    g_live.fg_has_access = true;
    g_live.fg_rtc_started = true;
    live_lock_release();
    (void)live_sess_recheck_draining_rtc_owner();
    cerr = cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc_gen);
    live_sess_room_log("rtc", cerr);
    if (cerr) live_sess_fail_room_owner(rtc_gen, "rtc", cerr);
    else {
        live_lock_acquire();
        live_sess_clear_older_draining_locked(rtc_gen);
        live_lock_release();
    }
}
#endif

void live_sess_continue_room_with_lease_owner(uint64_t gen, const xiaotai_ui_room_invite_t *invite,
                                              live_room_start_mode_t mode)
{
#if XIAOTAI_FEATURE_ROOM
    room_join_with_lease_owner(gen, invite ? invite->code : NULL, invite ? invite->password : NULL, mode);
#else
    (void)gen;
    (void)invite;
    (void)mode;
#endif
}

#if XIAOTAI_FEATURE_ROOM
void live_sess_start_room_owner(const xiaotai_ui_room_invite_t *invite, live_room_start_mode_t mode)
{
    const bool explicit_join = mode == LIVE_ROOM_START_INVITE && invite != NULL && invite->code[0] != '\0';
    const bool need_create_op = mode == LIVE_ROOM_START_CREATE_OPEN || mode == LIVE_ROOM_START_CREATE_PROTECTED;
    const bool has_invite = invite != NULL && (explicit_join || (mode == LIVE_ROOM_START_CREATE_PROTECTED && invite->password[0] != '\0'));
    live_lock_acquire();
    if (g_live.ai.io_stopping || live_sess_system_busy_locked() ||
        live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.pending_fg.lease.active || g_live.call.pending_dial.active ||
        (live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE && live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        return;
    }
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    const bool cloud_ready = has_cloud && g_live.cloud_ops.room_assignment != NULL &&
                             g_live.cloud_ops.room_connect != NULL && g_live.cloud_ops.rtc_start != NULL &&
                             (!explicit_join || g_live.cloud_ops.room_join != NULL) &&
                             (!need_create_op || g_live.cloud_ops.room_create != NULL);
    if (!cloud_ready) {
        live_view_count_last_failures_locked();
        live_view_set_room_error_locked(XIAOTAI_UI_ROOM_ERR_NETWORK);
        live_publish_locked();
        live_lock_release();
        live_sess_room_log("assignment", XIAOTAI_ERR_INVALID_STATE);
        return;
    }
    const uint64_t gen = live_alloc_gen_locked();
    live_lock_release();

    if (live_sess_flush_pending_room_drain() == XIAOTAI_ERR_BUSY) {
        live_lock_acquire();
        live_view_count_last_failures_locked();
        live_view_set_room_error_locked(XIAOTAI_UI_ROOM_ERR_NETWORK);
        live_publish_locked();
        live_lock_release();
        live_sess_arm_drain_retry_owner();
        live_sess_room_log("drain", XIAOTAI_ERR_BUSY);
        return;
    }

    const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK;
    const xiaotai_lease_request_t req = {
        .name = "room",
        .generation = gen,
        .resources = mask,
        .may_preempt = mode != LIVE_ROOM_START_RESUME,
        .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
    };
    xiaotai_lease_key_t key = {0};
    const xiaotai_err_t request_err = xiaotai_lease_request(&req, &key);
    if (request_err != XIAOTAI_OK) {
        live_start_rejected_owner("room lease", request_err);
        return;
    }
    xiaotai_lease_snapshot_t lsnap = {0};
    const xiaotai_err_t snapshot_err = xiaotai_lease_snapshot(key, &lsnap);
    if (snapshot_err != XIAOTAI_OK) {
        live_start_rejected_owner("room lease snapshot", snapshot_err);
        return;
    }

    if (lsnap.held == mask && lsnap.pending == 0U) {
        live_lock_acquire();
        g_live.fg_lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = true};
        g_live.fg_lease_draining_rtc_gen = 0U;
        live_lock_release();
        room_join_with_lease_owner(gen, invite ? invite->code : NULL, invite ? invite->password : NULL, mode);
        return;
    }

    live_lock_acquire();
    g_live.pending_fg = (live_pending_fg_t){
        .kind = LIVE_PENDING_FG_ROOM,
        .lease = {.key = key, .mask = mask, .active = true, .granted = false},
        .biz_gen = gen,
        .room_has_invite = has_invite,
        .room_allow_create = (mode == LIVE_ROOM_START_ASSIGNED_OR_CREATE),
        .room_mode = mode,
    };
    if (has_invite) g_live.pending_fg.room_invite = *invite;
    live_publish_locked();
    live_lock_release();
}

void live_sess_sync_assignment(int64_t version)
{
    live_lock_acquire();
    const uint64_t online = g_live.online_gen;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t ops = g_live.cloud_ops;
    live_lock_release();
    xiaotai_cloud_service_room room = {0};
    if (!online || !cs || !ops.room_assignment || ops.room_assignment(cs, &room)) return;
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
#endif

void live_room_signal(const xiaotai_cloud_service_room_signal *sig)
{
#if XIAOTAI_FEATURE_ROOM
    if (!sig || !sig->online_generation || !live_sess_enter_operation()) return;
    live_lock_acquire();
    const bool online_match = sig->online_generation == g_live.online_gen;
    const bool current = online_match && sig->assignment_version >= g_live.room.assignment_version;
    bool close = current && g_live.room.online == sig->online_generation &&
                 sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED &&
                 sig->room_id[0] && g_live.room.active.id[0] &&
                 !strcmp(sig->room_id, g_live.room.active.id);
    if (!close && online_match && g_live.room.online == sig->online_generation &&
        sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED && sig->room_id[0] &&
        (!sig->assignment_version || sig->assignment_version >= g_live.room.assignment_version)) {
        bool teardown_now = false;
        if (live_sess_record_room_closed_if_inflight_locked(sig->room_id, &teardown_now) && teardown_now) {
            close = true;
        }
    }
    const bool refresh = current && sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_ASSIGNMENT_CHANGED &&
                         (!sig->assignment_version || sig->assignment_version > g_live.room.assignment_version);
    if (g_live.call.resume_online == sig->online_generation &&
        (refresh || (online_match && sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED &&
                    (current || !sig->assignment_version) && sig->room_id[0] &&
                    !strcmp(sig->room_id, g_live.call.resume_room.id)))) {
        /* A closed room has no foreground session left to tear down during
         * a call. Retire its displayed code unless a newer sync replaced it. */
        if (!refresh && g_live.call.resume_room.version == g_live.room.assignment_version) {
            if (sig->assignment_version > g_live.room.assignment_version)
                g_live.room.assignment_version = sig->assignment_version;
            live_view_clear_room_code_locked();
            live_publish_locked();
        }
        live_clear_resume_locked();
    }
    if (close && sig->assignment_version > g_live.room.assignment_version) {
        g_live.room.assignment_version = sig->assignment_version;
    }
    live_lock_release();
    if (close) (void)live_sess_teardown_fg_activity_owner();
    else if (refresh) live_sess_sync_assignment(sig->assignment_version);
    live_sess_leave_operation();
#else
    (void)sig;
#endif
}
