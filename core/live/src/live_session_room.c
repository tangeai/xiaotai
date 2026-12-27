// SPDX-License-Identifier: MIT
/* Multi-party room / PTT / mic / pre-assigned join domain for core/desk live session. */
#include "live_session_internal.h"

#include <string.h>

#include "xiaotai/json.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"

void live_sess_cancel_room_timer_locked(void)
{
    if (g_live.room_timer_id) xiaotai_timer_cancel(g_live.room_timer_id);
    g_live.room_timer_id = 0;
    g_live.room_deadline_us = 0;
}

bool live_sess_has_pending_room_drain_locked(void)
{
    return g_live.room_drain_left || g_live.room_drain_leave;
}

/* Flush pending room LEFT/leave cleanup that previously hit BUSINESS contention.
 * Caller must hold g_sess.view_depth (owner) or be inside reset after views & workers
 * have exited. Zero heap allocation. */
xiaotai_err_t live_sess_flush_pending_room_drain(void)
{
    bool do_left = false;
    bool do_leave = false;
    xiaotai_cloud_service_link link = {0};
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;

    live_lock_acquire();
    do_left = g_live.room_drain_left;
    do_leave = g_live.room_drain_leave;
    if (do_left || do_leave) {
        link = g_live.room_drain_link;
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        has_cloud = g_live.has_cloud_ops && cs != NULL;
    }
    live_lock_release();

    if (!do_left && !do_leave) return XIAOTAI_OK;
    if (!has_cloud) {
        live_lock_acquire();
        g_live.room_drain_left = false;
        g_live.room_drain_leave = false;
        xiaotai_live_wipe(&g_live.room_drain_link, sizeof g_live.room_drain_link);
        if (xiaotai_on_owner()) live_sess_cancel_rtc_drain_timer_if_idle_locked();
        live_lock_release();
        return XIAOTAI_OK;
    }

    xiaotai_err_t left_err = XIAOTAI_OK;
    xiaotai_err_t leave_err = XIAOTAI_OK;
    if (do_left && cops.room_presence) {
        left_err = cops.room_presence(cs, &link, XIAOTAI_CLOUD_SERVICE_LEFT);
    }
    if (do_leave && cops.room_leave) {
        leave_err = cops.room_leave(cs, &link.room);
    }

    bool still_busy = false;
    live_lock_acquire();
    const bool same_link = strcmp(g_live.room_drain_link.room.id, link.room.id) == 0 &&
                           strcmp(g_live.room_drain_link.session_id, link.session_id) == 0;
    if (same_link) {
        if (do_left && left_err != XIAOTAI_ERR_BUSY) g_live.room_drain_left = false;
        if (do_leave && leave_err != XIAOTAI_ERR_BUSY) g_live.room_drain_leave = false;
        if (!g_live.room_drain_left && !g_live.room_drain_leave) {
            xiaotai_live_wipe(&g_live.room_drain_link, sizeof g_live.room_drain_link);
            if (xiaotai_on_owner()) live_sess_cancel_rtc_drain_timer_if_idle_locked();
        } else {
            still_busy = (do_left && left_err == XIAOTAI_ERR_BUSY) ||
                         (do_leave && leave_err == XIAOTAI_ERR_BUSY);
        }
    }
    live_lock_release();

    return still_busy ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

void live_sess_clear_room_private_locked(void)
{
    live_sess_cancel_room_timer_locked();
    g_live.join_sent = g_live.leaving = g_live.mic_pending = g_live.mic_queued = false;
    g_live.mic_request = 1;
    g_live.room_created_locally = false;
    xiaotai_live_wipe(g_live.room_local_password, sizeof g_live.room_local_password);
    memset(&g_live.active_room, 0, sizeof g_live.active_room);
    memset(g_live.room_session_id, 0, sizeof g_live.room_session_id);
    g_live.ai_handoff_target_pending_room_id[0] = '\0';
    g_live.room_closed_during_join_count = 0U;
    g_live.room_closed_during_join_gen = 0U;
    memset(g_live.room_closed_during_join, 0, sizeof g_live.room_closed_during_join);
    live_view_clear_room_code_locked();
    live_view_clear_talker_locked();
    xiaotai_mem_free(g_live.members);
    g_live.members = NULL;
    g_live.member_count = 0;
    live_view_clear_room_metrics_locked();
}

bool live_sess_room_id_closed_during_join_locked(uint64_t rtc_gen, const char *room_id)
{
    if (!room_id || !room_id[0] || rtc_gen == 0U || g_live.room_closed_during_join_gen != rtc_gen) return false;
    for (uint8_t i = 0U; i < g_live.room_closed_during_join_count && i < LIVE_ROOM_CLOSED_TRACK_CAP; ++i) {
        if (strcmp(g_live.room_closed_during_join[i], room_id) == 0) return true;
    }
    return false;
}

bool live_sess_record_room_closed_if_inflight_locked(const char *room_id, bool *out_teardown_now)
{
    if (out_teardown_now) *out_teardown_now = false;
    if (!room_id || !room_id[0]) return false;
    if (live_snap_locked()->room.state != XIAOTAI_UI_SESSION_CONNECTING || g_live.active_room.id[0] != '\0' ||
        g_live.fg_rtc_gen == 0U || (!g_live.ai_handoff_target_inflight && !g_live.ai_handoff_target_done_pending)) {
        return false;
    }
    if (g_live.ai_handoff_target_pending_room_id[0] != '\0') {
        if (strcmp(g_live.ai_handoff_target_pending_room_id, room_id) == 0) {
            if (out_teardown_now) *out_teardown_now = true;
            return true;
        }
        return false;
    }
    if (g_live.room_closed_during_join_gen != g_live.fg_rtc_gen) {
        g_live.room_closed_during_join_gen = g_live.fg_rtc_gen;
        g_live.room_closed_during_join_count = 0U;
        memset(g_live.room_closed_during_join, 0, sizeof g_live.room_closed_during_join);
    }
    if (!live_sess_room_id_closed_during_join_locked(g_live.fg_rtc_gen, room_id) &&
        g_live.room_closed_during_join_count < LIVE_ROOM_CLOSED_TRACK_CAP) {
        live_copy_utf8(g_live.room_closed_during_join[g_live.room_closed_during_join_count],
                       sizeof g_live.room_closed_during_join[0], room_id);
        ++g_live.room_closed_during_join_count;
    }
    return true;
}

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

void live_sess_format_session_id(uint64_t gen, char out[33])
{
    static const char hex[] = "0123456789abcdef";
    uint64_t hi = (uint64_t)xiaotai_time_us() ^ UINT64_C(0xA5A55A5A12345678);
    uint64_t lo = gen ^ UINT64_C(0x0F0F1E1E2D2D3C3C);
    for (unsigned i = 0U; i < 16U; ++i) {
        out[i] = hex[(hi >> ((15U - i) * 4U)) & 0xFU];
        out[16U + i] = hex[(lo >> ((15U - i) * 4U)) & 0xFU];
    }
    out[32] = '\0';
}

void live_sess_room_log(const char *stage, int err)
{
    XIAOTAI_LOGI(LIVE_TAG, "room stage=%s err=%d", stage, err);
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
    bool match = g_live.room_timer_id && (uintptr_t)rtc == (uintptr_t)ctx;
    if (match) g_live.room_timer_id = 0;
    live_lock_release();
    if (match) live_sess_fail_room_owner(rtc, "handshake", XIAOTAI_ERR_TIMEOUT);
}

static void room_left(void *ctx)
{
    live_lock_acquire();
    bool match = g_live.leaving && (uintptr_t)g_live.fg_rtc_gen == (uintptr_t)ctx;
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
    bool match = !g_live.ai_io_stopping &&
                 g_live.fg_rtc_gen == op->rtc_gen &&
                 live_snap_locked()->room.generation == op->biz_gen;
    live_lock_release();
    return match;
}

static bool room_command_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool leaving = g_live.leaving;
    live_lock_release();
    return !leaving && room_wire_current(op);
}

/* Presses made while this command waits do not queue more: it goes out with the
 * latest key state. */
static xiaotai_err_t room_send_mic(live_ai_io_op_t *op)
{
    live_lock_acquire();
    g_live.mic_queued = false;
    op->talk = live_snap_locked()->ptt != 0U;
    live_lock_release();
    const xiaotai_err_t e = op->cops.room_rtc_mic ? op->cops.room_rtc_mic(op->cs, op->rtc_gen, op->talk)
                                                  : XIAOTAI_ERR_NOT_SUPPORTED;
    if (e == XIAOTAI_ERR_BUSY) {
        live_lock_acquire();
        /* The room may have ended while the platform answered. */
        g_live.mic_queued = g_live.fg_rtc_gen == op->rtc_gen && live_snap_locked()->room.generation == op->biz_gen;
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
        if (op->kind == LIVE_ROOM_LEAVE) {
            e = op->cops.room_rtc_leave ? op->cops.room_rtc_leave(op->cs, op->rtc_gen) : XIAOTAI_ERR_NOT_SUPPORTED;
        } else if (op->kind == LIVE_ROOM_COMMAND && op->join) {
            e = op->cops.room_rtc_join ? op->cops.room_rtc_join(op->cs, op->rtc_gen) : XIAOTAI_ERR_NOT_SUPPORTED;
        } else if (op->kind == LIVE_ROOM_COMMAND) {
            e = room_send_mic(op);
        }
    } while (live_sess_busy_again(&wait, e, op, room_command_current));
    if (op->kind == LIVE_ROOM_LEAVE) {
        if (room_wire_current(op)) (void)xiaotai_run(room_left, (void *)(uintptr_t)op->rtc_gen);
    } else if (e && (e == XIAOTAI_ERR_BUSY ? room_command_current(op) : room_wire_current(op))) {
        XIAOTAI_LOGW(LIVE_TAG, "wire word=%u err=%d", (unsigned)op->word, (int)e);
        (void)xiaotai_run(room_wire_failed, (void *)(uintptr_t)op->rtc_gen);
    }
    if (!room_wire_current(op)) {
        live_sess_post_wire_drain_if_needed();
    }
}

static void room_command(uint64_t rtc, bool join, bool talk)
{
    live_lock_acquire();
    if (g_live.fg_rtc_gen != rtc || (join && (g_live.join_sent ||
        live_snap_locked()->room.state != XIAOTAI_UI_SESSION_CONNECTING))) {
        live_lock_release();
        return;
    }
    if (!join && g_live.mic_queued) {
        live_lock_release();
        return;
    }
    live_ai_io_op_t op = {.kind = LIVE_ROOM_COMMAND, .join = join, .talk = talk, .biz_gen = live_snap_locked()->room.generation,
                          .rtc_gen = rtc, .cs = g_live.cloud_session, .cops = g_live.cloud_ops, .word = ROOM_COMMAND};
    if (join) g_live.join_sent = true;
    else {
        ++g_live.mic_request;
        g_live.mic_pending = g_live.mic_queued = true;
    }
    live_lock_release();
    const xiaotai_err_t e = live_sess_enqueue_ai_io(&op);
    if (e) live_sess_fail_room_owner(rtc, join ? "join_room" : "set_mic_state", e);
}

static void activate_room(uint64_t rtc_gen)
{
    live_lock_acquire();
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    xiaotai_cloud_service_link link = {.room = g_live.active_room};
    memcpy(link.session_id, g_live.room_session_id, sizeof link.session_id);
    live_lock_release();
    const xiaotai_media_config_t mcfg = {
        .capture = true,
        .transmit = false, /* starts listening */
        .decode_audio = true,
        .playback = true,
        .video = XIAOTAI_VIDEO_OFF,
    };
    xiaotai_media_status_t mst = XIAOTAI_MEDIA_OK;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const xiaotai_media_audio_pair_t formats = {XIAOTAI_AUDIO_UP_PCMA_8K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET};
    mst = mops->prepare_audio ? mops->prepare_audio(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_CONTINUOUS,
                                                    XIAOTAI_H264_LIVE, formats) : XIAOTAI_MEDIA_UNSUPPORTED;
#else
    if (mops->prepare_profile) mst = mops->prepare_profile(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE);
#endif
    if (mst == XIAOTAI_MEDIA_OK) {
        live_lock_acquire();
        g_live.media_started = true;
        g_live.media_gen = rtc_gen;
        live_lock_release();
        if (mops->start) mst = mops->start(rtc_gen);
    }
    live_sess_room_log("media", mst);
    if (mst != XIAOTAI_MEDIA_OK) {
        live_sess_fail_room_owner(rtc_gen, "media", mst);
        return;
    }
    xiaotai_err_t err = live_sess_start_pump_for_gen(rtc_gen, LIVE_AUDIO_STREAM_ROOM, LIVE_VIDEO_STREAM_NONE);
    if (!err) err = cops.room_presence ? cops.room_presence(cs, &link, XIAOTAI_CLOUD_SERVICE_JOINED)
                                       : XIAOTAI_ERR_NOT_SUPPORTED;
    live_lock_acquire();
    if (g_live.fg_rtc_gen == rtc_gen && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING) {
        if (live_sess_deadline_expired(g_live.room_deadline_us)) err = XIAOTAI_ERR_TIMEOUT;
        if (!err && !g_live.ai_io_stopping) {
            live_sess_cancel_room_timer_locked();
            live_view_set_room_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
            g_live.room_start_us = xiaotai_time_us();
            live_publish_locked();
        }
    }
    live_lock_release();
    if (err) live_sess_fail_room_owner(rtc_gen, "presence", err);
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

static void room_join_with_lease_owner(uint64_t gen, const char *join_code, const char *join_password,
                                       live_room_start_mode_t mode)
{
    const bool explicit_join = mode == LIVE_ROOM_START_INVITE && join_code != NULL && join_code[0] != '\0';
    const bool create_open = mode == LIVE_ROOM_START_CREATE_OPEN;
    const bool create_protected = mode == LIVE_ROOM_START_CREATE_PROTECTED;
    const bool allow_create = mode == LIVE_ROOM_START_ASSIGNED_OR_CREATE;
    live_lock_acquire();
    if (g_live.ai_io_stopping || live_sess_system_busy_locked() ||
        live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_passive ||
        g_live.view_closing || g_live.view_waiting_drain ||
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

    xiaotai_cloud_service_room room = {0};
    bool created_locally = false;
    bool has_password = false;
    char local_pw[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U] = {0};
    xiaotai_err_t err = XIAOTAI_OK;

    const char *stage = explicit_join ? "join" : (need_create_op ? "create" : "assignment");
    if (explicit_join) {
        /* Explicit code join (6+4 invite or open room with empty password):
         * NEVER fall back to room_create or fabricate an assignment! */
        const char *pw = join_password ? join_password : "";
        has_password = pw[0] != '\0';
        err = cops.room_join(cs, join_code, pw);
        live_sess_room_log(stage, err);
        if (err == XIAOTAI_OK) {
            stage = "assignment";
            err = cops.room_assignment(cs, &room);
            live_sess_room_log(stage, err);
        }
        if (err == XIAOTAI_OK && (!room.assigned || !room.id[0] || strcmp(room.code, join_code) != 0)) {
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        }
    } else if (create_open || create_protected) {
        if (create_protected) {
            if (join_password && join_password[0] != '\0') {
                memcpy(local_pw, join_password, XIAOTAI_UI_ROOM_PASSWORD_DIGITS);
                local_pw[XIAOTAI_UI_ROOM_PASSWORD_DIGITS] = '\0';
            } else {
                generate_room_password(gen, local_pw);
            }
            has_password = true;
        } else {
            local_pw[0] = '\0';
            has_password = false;
        }
        stage = "create";
        err = cops.room_create(cs, local_pw);
        live_sess_room_log(stage, err);
        if (err == XIAOTAI_OK) {
            stage = "assignment";
            err = cops.room_assignment(cs, &room);
            live_sess_room_log(stage, err);
        }
        if (err == XIAOTAI_OK && (!room.assigned || !room.id[0] || !room.code[0])) {
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        }
        if (err == XIAOTAI_OK) created_locally = true;
    } else {
        stage = "assignment";
        err = cops.room_assignment(cs, &room);
        live_sess_room_log(stage, err);
        if (err == XIAOTAI_OK && !room.assigned) {
            if (!allow_create) {
                /* XIAOTAI_UI_ROOM_JOIN_ASSIGNED: strictly pre-assigned/recent
                 * room only; never create a room and clear any stale cached code. */
                live_lock_acquire();
                if (online == g_live.online_gen && !g_live.ai_io_stopping &&
                    live_snap_locked()->room.state == XIAOTAI_UI_SESSION_IDLE) {
                    const int64_t ver = room.version ? room.version : g_live.assignment_version;
                    if (ver >= g_live.assignment_version) {
                        g_live.assignment_version = ver;
                        live_view_clear_room_code_locked();
                    }
                }
                live_lock_release();
                err = XIAOTAI_ERR_NOT_FOUND;
            } else if (!cops.room_create) {
                err = XIAOTAI_ERR_INVALID_STATE;
            } else {
                generate_room_password(gen, local_pw);
                has_password = true;
                stage = "create";
                err = cops.room_create(cs, local_pw);
                live_sess_room_log(stage, err);
                if (err == XIAOTAI_OK) {
                    stage = "assignment";
                    err = cops.room_assignment(cs, &room);
                    live_sess_room_log(stage, err);
                }
                if (err == XIAOTAI_OK && (!room.assigned || !room.id[0] || !room.code[0])) {
                    err = XIAOTAI_ERR_INVALID_RESPONSE;
                }
                if (err == XIAOTAI_OK) created_locally = true;
            }
        } else if (err == XIAOTAI_OK && (!room.id[0] || !room.code[0])) {
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        }
    }

    if (err != XIAOTAI_OK) {
        live_sess_room_log(stage, err);
        live_lock_acquire();
        live_view_count_last_failures_locked();
        live_view_set_room_error_locked(map_room_error(err, stage));
        live_publish_locked();
        live_lock_release();
        xiaotai_live_wipe(local_pw, sizeof local_pw);
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }

    char session_id[33];
    live_sess_format_session_id(gen, session_id);
    xiaotai_cloud_service_link link = {.room = room};
    memcpy(link.session_id, session_id, sizeof link.session_id);

    live_lock_acquire();
    if (online != g_live.online_gen || room.version < g_live.assignment_version || g_live.ai_io_stopping) {
        live_lock_release();
        xiaotai_live_wipe(local_pw, sizeof local_pw);
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_rtc_started = false;
    g_live.mic_request = 1;
    g_live.room_preserve_assignment = false;
    live_view_set_room_generation_locked(gen);
    live_view_set_room_state_locked(XIAOTAI_UI_SESSION_CONNECTING);
    live_view_set_room_elapsed_s_locked(0U);
    live_view_set_room_error_locked(XIAOTAI_UI_ROOM_ERR_NONE);
    live_view_set_room_has_password_locked(has_password ? 1U : 0U);
    live_view_set_room_created_locally_locked(created_locally ? 1U : 0U);
    g_live.active_room = room;
    g_live.room_online = g_live.online_gen;
    g_live.assignment_version = room.version;
    memcpy(g_live.room_session_id, session_id, sizeof g_live.room_session_id);
    live_view_set_room_code_locked(room.code);
    g_live.room_created_locally = created_locally;
    if (created_locally && has_password) {
        memcpy(g_live.room_local_password, local_pw, sizeof g_live.room_local_password);
    } else {
        xiaotai_live_wipe(g_live.room_local_password, sizeof g_live.room_local_password);
    }
    xiaotai_live_wipe(local_pw, sizeof local_pw);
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
    g_live.room_timer_id = tid;
    g_live.room_deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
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

void live_sess_continue_room_with_lease_owner(uint64_t gen, const xiaotai_ui_room_invite_t *invite,
                                              live_room_start_mode_t mode)
{
    room_join_with_lease_owner(gen, invite ? invite->code : NULL, invite ? invite->password : NULL, mode);
}

void live_sess_start_room_owner(const xiaotai_ui_room_invite_t *invite, live_room_start_mode_t mode)
{
    const bool explicit_join = mode == LIVE_ROOM_START_INVITE && invite != NULL && invite->code[0] != '\0';
    const bool need_create_op = mode == LIVE_ROOM_START_CREATE_OPEN || mode == LIVE_ROOM_START_CREATE_PROTECTED;
    const bool has_invite = invite != NULL && (explicit_join || (mode == LIVE_ROOM_START_CREATE_PROTECTED && invite->password[0] != '\0'));
    live_lock_acquire();
    if (g_live.ai_io_stopping || live_sess_system_busy_locked() ||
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
        .may_preempt = true,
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
        room.version = version ? version : g_live.assignment_version;
    if (online == g_live.online_gen && !g_live.ai_io_stopping &&
        room.version >= version && room.version >= g_live.assignment_version) {
        g_live.assignment_version = room.version;
        if (live_snap_locked()->room.state == XIAOTAI_UI_SESSION_IDLE) {
            live_view_set_room_code_locked(room.assigned ? room.code : "");
            live_publish_locked();
        }
    }
    live_lock_release();
}

void live_room_signal(const xiaotai_cloud_service_room_signal *sig)
{
    if (!sig || !sig->online_generation || !live_sess_enter_operation()) return;
    live_lock_acquire();
    const bool online_match = sig->online_generation == g_live.online_gen;
    const bool current = online_match && sig->assignment_version >= g_live.assignment_version;
    bool close = current && g_live.room_online == sig->online_generation &&
                 sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED &&
                 sig->room_id[0] && g_live.active_room.id[0] &&
                 !strcmp(sig->room_id, g_live.active_room.id);
    if (!close && online_match && g_live.room_online == sig->online_generation &&
        sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED && sig->room_id[0] &&
        (!sig->assignment_version || sig->assignment_version >= g_live.assignment_version)) {
        bool teardown_now = false;
        if (live_sess_record_room_closed_if_inflight_locked(sig->room_id, &teardown_now) && teardown_now) {
            close = true;
        }
    }
    const bool refresh = current && sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_ASSIGNMENT_CHANGED &&
                         (!sig->assignment_version || sig->assignment_version > g_live.assignment_version);
    if (close && sig->assignment_version > g_live.assignment_version) {
        g_live.assignment_version = sig->assignment_version;
    }
    live_lock_release();
    if (close) (void)live_sess_teardown_fg_activity_owner();
    else if (refresh) live_sess_sync_assignment(sig->assignment_version);
    live_sess_leave_operation();
}

static xiaotai_err_t read_members(uint64_t rtc)
{
    enum { MEMBER_LIMIT = 100 };
    live_lock_acquire();
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t ops = g_live.cloud_ops;
    const bool active = rtc == g_live.fg_rtc_gen && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_ACTIVE &&
                        !g_live.leaving && !g_live.ai_io_stopping;
    live_lock_release();
    if (!active || !cs || !ops.room_member_read) return XIAOTAI_OK;
    /* Keep the published table until every row of the new revision is available. */
    xiaotai_ui_room_member_t *next = NULL;
    uint64_t revision = 0;
    uint16_t count = 0;
    for (uint16_t i = 0; ; ++i) {
        xiaotai_cloud_service_room_member m = {0};
        xiaotai_err_t e = ops.room_member_read(cs, rtc, revision, i, &m);
        if (!i && e == XIAOTAI_ERR_NOT_FOUND) break;
        if (e || !m.revision || m.count > MEMBER_LIMIT || m.count <= i ||
            (i && (m.revision != revision || m.count != count))) {
            xiaotai_mem_free(next);
            return e ? e : XIAOTAI_ERR_INVALID_RESPONSE;
        }
        if (!i) {
            revision = m.revision;
            count = m.count;
            next = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, count, sizeof *next);
            if (!next) return XIAOTAI_ERR_NO_MEM;
        }
        live_copy_utf8(next[i].name, sizeof next[i].name, m.name);
        next[i].speaking = m.speaking;
        if (i + 1 == count) break;
    }
    live_lock_acquire();
    if (rtc == g_live.fg_rtc_gen && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_ACTIVE &&
        !g_live.leaving && !g_live.ai_io_stopping) {
        xiaotai_ui_room_member_t *old = g_live.members;
        g_live.members = next;
        next = old;
        g_live.member_count = count;
        live_view_set_room_members_locked(count);
        live_publish_locked();
    }
    live_lock_release();
    xiaotai_mem_free(next);
    return XIAOTAI_OK;
}

void live_sess_room_refresh_members_owner(uint64_t rtc_gen)
{
    const xiaotai_err_t err = live_sess_busy_can_run(LIVE_BUSY_MEMBERS, rtc_gen)
        ? read_members(rtc_gen) : XIAOTAI_ERR_INVALID_STATE;
    (void)live_sess_busy_later_owner(LIVE_BUSY_MEMBERS, rtc_gen, err);
}

void live_sess_room_ptt_action_owner(uint64_t generation, bool talk)
{
    bool match = false;
    uint64_t rtc_gen = 0U;
    const xiaotai_live_media_ops_t *mops = NULL;
    live_lock_acquire();
    if (!g_live.leaving && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_ACTIVE &&
        live_snap_locked()->room.generation == generation) {
        match = true;
        rtc_gen = g_live.fg_rtc_gen;
        live_view_set_ptt_locked(talk ? 1U : 0U);
        mops = live_media_ops();
        live_publish_locked();
    }
    live_lock_release();
    if (match && rtc_gen && mops && mops->set_capture) {
        xiaotai_media_status_t status = mops->set_capture(rtc_gen, talk);
        if (status != XIAOTAI_MEDIA_OK) live_sess_fail_room_owner(rtc_gen, "capture", status);
        else room_command(rtc_gen, false, talk);
    } else if (match) {
        live_sess_fail_room_owner(rtc_gen, "capture", XIAOTAI_ERR_NOT_SUPPORTED);
    } else {
        live_diag_count_stale();
    }
}

static void room_exit_action_owner(uint64_t generation, bool preserve_assignment)
{
    live_lock_acquire();
    if (g_live.leaving || live_snap_locked()->room.state == XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->room.generation != generation) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    g_live.room_preserve_assignment = preserve_assignment;
    if (live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING) {
        live_lock_release();
        (void)live_sess_teardown_fg_activity_owner();
        return;
    }
    /* Close the uplink now. Send the notification on the same worker
     * as PTT and bound the wait even if the completion cannot be queued. */
    g_live.leaving = true;
    live_view_set_ptt_locked(0);
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    live_ai_io_op_t op = {.kind = LIVE_ROOM_LEAVE, .biz_gen = generation, .rtc_gen = g_live.fg_rtc_gen,
                          .cs = g_live.cloud_session, .cops = g_live.cloud_ops, .word = ROOM_COMMAND};
    live_publish_locked();
    live_lock_release();
    if (mops->set_capture) (void)mops->set_capture(op.rtc_gen, false);
    void *ctx = (void *)(uintptr_t)op.rtc_gen;
    uint32_t tid;
    if (xiaotai_timer_start(500, room_left, ctx, &tid)) {
        room_left(ctx);
        return;
    }
    live_lock_acquire();
    g_live.room_timer_id = tid;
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
    const bool ready = g_live.fg_has_access && !g_live.join_sent;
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
        room_command(ev->generation, true, false);
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED || ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
        live_sess_fail_room_owner(ev->generation, "rtc", ev->result ? ev->result : XIAOTAI_FAIL);
    }
    return true;
}

static bool room_audio(const xiaotai_json_doc_t *doc, int result, const char *name)
{
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const bool packet = !strcmp(name, "output_audio");
#else
    const bool packet = false;
#endif
    int audio = xiaotai_json_get(doc, result, name);
    int64_t n;
    char codec[12];
    return !xiaotai_json_string(doc, xiaotai_json_get(doc, audio, "codec"), codec, sizeof codec, NULL) &&
           !strcmp(codec, packet ? "opus" : "g711a") &&
           !xiaotai_json_int(doc, xiaotai_json_get(doc, audio, "channels"), &n) && n == 1 &&
           !xiaotai_json_int(doc, xiaotai_json_get(doc, audio, "sample_rate"), &n) && n == (packet ? 16000 : 8000);
}

static void room_peer_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
    xiaotai_json_doc_t doc;
    xiaotai_json_token_t tokens[48];
    size_t count;
    if (ev->size > sizeof ev->data ||
        xiaotai_json_parse((const char *)ev->data, ev->size, tokens, 48, &count, &doc)) return;
    char room[65];
    int64_t id;
    if (xiaotai_json_int(&doc, xiaotai_json_get(&doc, 0, "id"), &id)) return;
    int result = xiaotai_json_get(&doc, 0, "result");
    int rid = xiaotai_json_get(&doc, result, "room_id");
    live_lock_acquire();
    bool current = !g_live.ai_io_stopping && g_live.fg_rtc_gen == ev->generation && g_live.join_sent;
    bool joining = current && id == 1 && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING;
    bool mic = current && g_live.mic_pending && id == g_live.mic_request && !g_live.leaving &&
               live_snap_locked()->room.state == XIAOTAI_UI_SESSION_ACTIVE;
    if (mic) g_live.mic_pending = false;
    /* Older servers return only session_id and audio. The request is bound
     * to one room per RTC generation. Check an echoed room whenever present. */
    bool valid = result >= 0 && tokens[result].type == XIAOTAI_JSON_OBJECT && xiaotai_json_get(&doc, 0, "error") < 0 &&
                 (rid < 0 || (!xiaotai_json_string(&doc, rid, room, sizeof room, NULL) &&
                              !strcmp(room, g_live.active_room.id)));
    if (joining && live_sess_deadline_expired(g_live.room_deadline_us)) valid = false;
    live_lock_release();
    if (!joining && !mic) return;
    if (joining) {
        char session[65];
        valid = valid && !xiaotai_json_string(&doc, xiaotai_json_get(&doc, result, "session_id"),
                                              session, sizeof session, NULL) && session[0] &&
                room_audio(&doc, result, "input_audio") && room_audio(&doc, result, "output_audio");
    }
    if (!valid) {
        live_sess_fail_room_owner(ev->generation, joining ? "join_room" : "set_mic_state",
                                  XIAOTAI_ERR_INVALID_RESPONSE);
    } else if (joining) {
        activate_room(ev->generation);
    }
}

void live_sess_room_on_rtc_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping) {
        live_lock_release();
        return;
    }
    ++g_sess.view_depth;
    live_lock_release();

    room_peer_command(ev);
    live_sess_room_refresh_members_owner(ev->generation);

    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
}
