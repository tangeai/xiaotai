// SPDX-License-Identifier: MIT
/* Assignment, lease acquisition, creation and join. */
#include "../../internal/intercom_domain.h"
#include "xiaotai/port/os.h"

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

/* Resolve the assignment before committing any session state. An explicit
 * invite must match exactly and never falls back to creating a room. */
static xiaotai_err_t select_room_owner(xiaotai_cloud_service_session *cs, const room_service_ops_t *ops,
                                       uint64_t gen, uint64_t online, live_room_start_mode_t mode,
                                       const char *code, const char *password, room_selection_t *out)
{
    xiaotai_cloud_service_room *room = &out->room;
    const bool invite = mode == LIVE_ROOM_START_INVITE && code && code[0];
    xiaotai_err_t err;
    if (mode == LIVE_ROOM_START_RESUME) {
        out->stage = "resume";
        return room_join_owner.resume(online, room) ? XIAOTAI_OK : XIAOTAI_ERR_NOT_FOUND;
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
                room_join_owner.unassigned(online, room->version);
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

static room_start_t room_start(uint64_t gen, const xiaotai_ui_room_invite_t *invite, live_room_start_mode_t mode)
{
    return (room_start_t){
        .gen = gen, .mode = mode, .invite = invite,
        .joining = mode == LIVE_ROOM_START_INVITE && invite && invite->code[0],
        .creating = mode == LIVE_ROOM_START_CREATE_OPEN || mode == LIVE_ROOM_START_CREATE_PROTECTED,
    };
}

bool room_cloud_ready(const room_start_t *start, const room_service_ops_t *ops)
{
    return ops->room_assignment && ops->room_connect && ops->rtc_start &&
           (!start->joining || ops->room_join) && (!start->creating || ops->room_create);
}

static bool drained(void)
{
    if (live_sess_flush_pending_room_drain() != XIAOTAI_ERR_BUSY) return true;
    room_join_owner.failure(XIAOTAI_UI_ROOM_ERR_NETWORK);
    room_join_owner.retry_drain();
    live_sess_room_log("drain", XIAOTAI_ERR_BUSY);
    return false;
}

void room_store_selection(live_room_domain_t *room, const room_selection_t *selection,
                          uint64_t online, const char session_id[33])
{
    room->mic_request = ROOM_JOIN_REQUEST;
    room->exit_policy = ROOM_RELEASE_ASSIGNMENT;
    room->active = selection->room;
    room->online = online;
    room->assignment_version = selection->room.version;
    memcpy(room->session_id, session_id, sizeof room->session_id);
    if (selection->origin == ROOM_LOCAL_PROTECTED) {
        memcpy(room->local_password, selection->password, sizeof room->local_password);
    } else {
        xiaotai_live_wipe(room->local_password, sizeof room->local_password);
    }
}

static void join_with_lease(room_start_t start)
{
    room_login_t login;
    if (!room_join_owner.admit(&start, &login) || !drained()) {
        room_join_owner.release();
        return;
    }
    const xiaotai_ui_room_invite_t *invite = start.invite;
    const room_service_ops_t *ops = &login.cloud.ops;
    xiaotai_cloud_service_session *cs = login.cloud.cs;
    room_selection_t selection = {0};
    xiaotai_err_t err = select_room_owner(cs, ops, start.gen, login.online, start.mode,
                                          invite ? invite->code : NULL, invite ? invite->password : NULL, &selection);
    if (err) {
        live_sess_room_log(selection.stage, err);
        room_join_owner.failure(map_room_error(err, selection.stage));
        xiaotai_live_wipe(selection.password, sizeof selection.password);
        room_join_owner.release();
        return;
    }

    xiaotai_cloud_service_link link = {.room = selection.room};
    room_join_owner.session_id(start.gen, link.session_id);
    const uint64_t rtc_gen = room_join_owner.commit(start.gen, login.online, &selection, link.session_id);
    if (!rtc_gen) {
        xiaotai_live_wipe(selection.password, sizeof selection.password);
        room_join_owner.release();
        return;
    }

    xiaotai_cloud_service_access acc = {0};
    xiaotai_err_t cerr = ops->room_connect(cs, &link, &acc);
    live_sess_room_log("token", cerr);
    if (cerr) {
        room_session.fail(rtc_gen, "token", cerr);
        return;
    }
    cerr = room_join_owner.arm(rtc_gen, login.timeout, acc.ref);
    if (cerr) {
        room_session.fail(rtc_gen, "timer", cerr);
        return;
    }
    cerr = ops->rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc_gen);
    live_sess_room_log("rtc", cerr);
    if (cerr) room_session.fail(rtc_gen, "rtc", cerr);
    else room_join_owner.started(rtc_gen);
}
#endif

void live_sess_continue_room_with_lease_owner(uint64_t gen, const xiaotai_ui_room_invite_t *invite,
                                              live_room_start_mode_t mode)
{
#if XIAOTAI_FEATURE_ROOM
    join_with_lease(room_start(gen, invite, mode));
#else
    (void)gen;
    (void)invite;
    (void)mode;
#endif
}

#if XIAOTAI_FEATURE_ROOM
void live_sess_start_room_owner(const xiaotai_ui_room_invite_t *invite, live_room_start_mode_t mode)
{
    room_start_t start = room_start(0, invite, mode);
    if (!room_join_owner.admit(&start, NULL) || !drained()) return;
    const uint64_t gen = start.gen;
    const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK;
    const xiaotai_lease_request_t req = {
        .name = "room",
        .generation = gen,
        .resources = mask,
        .may_preempt = mode != LIVE_ROOM_START_RESUME,
        .deadline_us = xiaotai_time_us() + room_join_owner.lease_timeout_us,
    };
    xiaotai_lease_key_t key = {0};
    const xiaotai_err_t request_err = xiaotai_lease_request(&req, &key);
    if (request_err != XIAOTAI_OK) {
        room_join_owner.reject("room lease", request_err);
        return;
    }
    xiaotai_lease_snapshot_t lsnap = {0};
    const xiaotai_err_t snapshot_err = xiaotai_lease_snapshot(key, &lsnap);
    if (snapshot_err != XIAOTAI_OK) {
        room_join_owner.reject("room lease snapshot", snapshot_err);
        return;
    }

    const bool granted = lsnap.held == mask && lsnap.pending == 0U;
    const bool save = start.joining || (mode == LIVE_ROOM_START_CREATE_PROTECTED && invite && invite->password[0]);
    room_join_owner.grant(&start, key, mask, granted, save);
    if (granted) join_with_lease(start);
}

void live_sess_sync_assignment(int64_t version)
{
    room_cloud_t cloud;
    const uint64_t online = room_join_owner.login(&cloud);
    xiaotai_cloud_service_room room = {0};
    if (!online || !cloud.cs || !cloud.ops.room_assignment || cloud.ops.room_assignment(cloud.cs, &room)) return;
    room_join_owner.sync(online, version, room);
}

/* Owner supplies login matches and serializes invalidation of any call resume. */
room_update_t room_signal_update(live_room_domain_t *room, const xiaotai_cloud_service_room_signal *sig,
                                 room_signal_context_t context)
{
    const bool online_match = context.online;
    const bool current = online_match && sig->assignment_version >= room->assignment_version;
    bool close = current && context.same_login &&
                 sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED &&
                 sig->room_id[0] && room->active.id[0] &&
                 !strcmp(sig->room_id, room->active.id);
    if (!close && online_match && context.same_login &&
        sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED && sig->room_id[0] &&
        (!sig->assignment_version || sig->assignment_version >= room->assignment_version)) {
        bool teardown_now = false;
        if (room_join_owner.record_close(sig->room_id, &teardown_now) && teardown_now) {
            close = true;
        }
    }
    const bool refresh = current && sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_ASSIGNMENT_CHANGED &&
                         (!sig->assignment_version || sig->assignment_version > room->assignment_version);
    if (context.can_resume &&
        (refresh || (online_match && sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED &&
                    (current || !sig->assignment_version) && sig->room_id[0] &&
                    !strcmp(sig->room_id, context.resume_id)))) {
        /* A closed room has no foreground session left to tear down during
         * a call. Retire its displayed code unless a newer sync replaced it. */
        if (!refresh && context.resume_version == room->assignment_version) {
            if (sig->assignment_version > room->assignment_version)
                room->assignment_version = sig->assignment_version;
            room_join_owner.clear_code();
            room_join_owner.publish();
        }
        room_join_owner.clear_resume();
    }
    if (close && sig->assignment_version > room->assignment_version) {
        room->assignment_version = sig->assignment_version;
    }
    return close ? ROOM_CLOSE : refresh ? ROOM_REFRESH : ROOM_IGNORE;
}
#endif

void live_room_signal(const xiaotai_cloud_service_room_signal *sig)
{
#if XIAOTAI_FEATURE_ROOM
    if (!sig || !sig->online_generation || !room_join_owner.enter()) return;
    const room_update_t update = room_join_owner.signal(sig);
    if (update == ROOM_CLOSE) room_session.teardown();
    else if (update == ROOM_REFRESH) live_sess_sync_assignment(sig->assignment_version);
    room_join_owner.leave();
#else
    (void)sig;
#endif
}
