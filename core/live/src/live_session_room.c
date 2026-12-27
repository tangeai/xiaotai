// SPDX-License-Identifier: MIT
/* Multi-party room / PTT / mic / pre-assigned join domain for core/desk live session. */
#include "live_session_internal.h"

#include <string.h>

#include "xiaotai/json.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"

void live_sess_cancel_room_timer_locked(void)
{
    if (g_live.room.timer_id) xiaotai_timer_cancel(g_live.room.timer_id);
    g_live.room.timer_id = 0;
    g_live.room.deadline_us = 0;
}

bool live_sess_has_pending_room_drain_locked(void)
{
    return g_live.room.drain != 0U;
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
    do_left = (g_live.room.drain & ROOM_DRAIN_LEFT) != 0U;
    do_leave = (g_live.room.drain & ROOM_DRAIN_LEAVE) != 0U;
    if (do_left || do_leave) {
        link = g_live.room.drain_link;
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        has_cloud = g_live.has_cloud_ops && cs != NULL;
    }
    live_lock_release();

    if (!do_left && !do_leave) return XIAOTAI_OK;
    if (!has_cloud) {
        live_lock_acquire();
        g_live.room.drain = 0U;
        xiaotai_live_wipe(&g_live.room.drain_link, sizeof g_live.room.drain_link);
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
    const bool same_link = strcmp(g_live.room.drain_link.room.id, link.room.id) == 0 &&
                           strcmp(g_live.room.drain_link.session_id, link.session_id) == 0;
    if (same_link) {
        if (do_left && left_err != XIAOTAI_ERR_BUSY) g_live.room.drain &= ~ROOM_DRAIN_LEFT;
        if (do_leave && leave_err != XIAOTAI_ERR_BUSY) g_live.room.drain &= ~ROOM_DRAIN_LEAVE;
        if (!g_live.room.drain) {
            xiaotai_live_wipe(&g_live.room.drain_link, sizeof g_live.room.drain_link);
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
    g_live.room.mic = 0U;
    g_live.room.mic_request = 1;
    xiaotai_live_wipe(g_live.room.local_password, sizeof g_live.room.local_password);
    memset(&g_live.room.active, 0, sizeof g_live.room.active);
    memset(g_live.room.session_id, 0, sizeof g_live.room.session_id);
    g_live.ai_handoff_target_pending_room_id[0] = '\0';
    g_live.room.closed_during_join_count = 0U;
    g_live.room.closed_during_join_gen = 0U;
    memset(g_live.room.closed_during_join, 0, sizeof g_live.room.closed_during_join);
    live_view_clear_room_code_locked();
    live_view_clear_talker_locked();
    xiaotai_mem_free(g_live.room.members);
    g_live.room.members = NULL;
    g_live.room.member_count = 0;
    live_view_clear_room_metrics_locked();
}

bool live_sess_room_id_closed_during_join_locked(uint64_t rtc_gen, const char *room_id)
{
    if (!room_id || !room_id[0] || rtc_gen == 0U || g_live.room.closed_during_join_gen != rtc_gen) return false;
    for (uint8_t i = 0U; i < g_live.room.closed_during_join_count && i < LIVE_ROOM_CLOSED_TRACK_CAP; ++i) {
        if (strcmp(g_live.room.closed_during_join[i], room_id) == 0) return true;
    }
    return false;
}

bool live_sess_record_room_closed_if_inflight_locked(const char *room_id, bool *out_teardown_now)
{
    if (out_teardown_now) *out_teardown_now = false;
    if (!room_id || !room_id[0]) return false;
    if (live_snap_locked()->room.state != XIAOTAI_UI_SESSION_CONNECTING || g_live.room.active.id[0] != '\0' ||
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
    const uint64_t rtc = g_live.fg_rtc_gen;
    if (g_live.room.closed_during_join_gen != rtc) {
        g_live.room.closed_during_join_gen = rtc;
        g_live.room.closed_during_join_count = 0U;
        memset(g_live.room.closed_during_join, 0, sizeof g_live.room.closed_during_join);
    }
    if (!live_sess_room_id_closed_during_join_locked(rtc, room_id) &&
        g_live.room.closed_during_join_count < LIVE_ROOM_CLOSED_TRACK_CAP) {
        const uint8_t index = g_live.room.closed_during_join_count;
        live_copy_utf8(g_live.room.closed_during_join[index],
                       sizeof g_live.room.closed_during_join[0], room_id);
        ++g_live.room.closed_during_join_count;
    }
    return true;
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
    bool match = g_live.room.timer_id && (uintptr_t)rtc == (uintptr_t)ctx;
    if (match) g_live.room.timer_id = 0;
    live_lock_release();
    if (match) live_sess_fail_room_owner(rtc, "handshake", XIAOTAI_ERR_TIMEOUT);
}

static void activate_room(uint64_t rtc_gen)
{
    live_lock_acquire();
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    xiaotai_cloud_service_link link = {.room = g_live.room.active};
    memcpy(link.session_id, g_live.room.session_id, sizeof link.session_id);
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
        if (live_sess_deadline_expired(g_live.room.deadline_us)) err = XIAOTAI_ERR_TIMEOUT;
        if (!err && !g_live.ai_io_stopping && live_view_room_step_locked(ROOM_MEDIA_READY)) {
            live_sess_cancel_room_timer_locked();
            g_live.room.start_us = xiaotai_time_us();
            live_publish_locked();
        }
    }
    live_lock_release();
    if (err) live_sess_fail_room_owner(rtc_gen, "presence", err);
}

static xiaotai_err_t read_members(uint64_t rtc)
{
    enum { MEMBER_LIMIT = 100 };
    live_lock_acquire();
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t ops = g_live.cloud_ops;
    const bool active = rtc == g_live.fg_rtc_gen && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_ACTIVE &&
                        g_live.room.phase != ROOM_LEAVING && !g_live.ai_io_stopping;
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
        g_live.room.phase != ROOM_LEAVING && !g_live.ai_io_stopping) {
        xiaotai_ui_room_member_t *old = g_live.room.members;
        g_live.room.members = next;
        next = old;
        g_live.room.member_count = count;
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
    bool current = !g_live.ai_io_stopping && g_live.fg_rtc_gen == ev->generation;
    bool joining = current && id == 1 && g_live.room.phase == ROOM_JOINING;
    bool mic = current && (g_live.room.mic & ROOM_MIC_PENDING) && id == g_live.room.mic_request &&
               g_live.room.phase == ROOM_ACTIVE;
    if (mic) g_live.room.mic &= ~ROOM_MIC_PENDING;
    /* Older servers return only session_id and audio. The request is bound
     * to one room per RTC generation. Check an echoed room whenever present. */
    bool valid = result >= 0 && tokens[result].type == XIAOTAI_JSON_OBJECT && xiaotai_json_get(&doc, 0, "error") < 0 &&
                 (rid < 0 || (!xiaotai_json_string(&doc, rid, room, sizeof room, NULL) &&
                              !strcmp(room, g_live.room.active.id)));
    if (joining && live_sess_deadline_expired(g_live.room.deadline_us)) valid = false;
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
