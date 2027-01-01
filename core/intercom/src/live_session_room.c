// SPDX-License-Identifier: MIT
/* Multi-party room / PTT / mic / pre-assigned join domain for core/desk live session. */
#include "../../internal/intercom_domain.h"

#include <string.h>

#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

bool room_finish_drain(live_room_domain_t *room, const room_drain_t *snapshot, uint8_t busy)
{
    const xiaotai_cloud_service_link *link = &snapshot->link;
    if (!snapshot->available) {
        room->drain = 0;
    } else {
        if (strcmp(room->drain_link.room.id, link->room.id) ||
            strcmp(room->drain_link.session_id, link->session_id)) return false;
        room->drain &= ~(snapshot->pending & ~busy);
    }
    if (!room->drain) xiaotai_live_wipe(&room->drain_link, sizeof room->drain_link);
    return true;
}

/* Retry departure and assignment release independently. The owner snapshots
 * the link before both calls, then reconciles only that link's results. */
xiaotai_err_t live_sess_flush_pending_room_drain(void)
{
    room_drain_t snapshot = {0};
    room_cleanup.snapshot(&snapshot);
    if (!snapshot.pending) return XIAOTAI_OK;

    uint8_t busy = 0;
    if (snapshot.available) {
        const room_service_ops_t *ops = &snapshot.cloud.ops;
        xiaotai_cloud_service_session *cs = snapshot.cloud.cs;
        if ((snapshot.pending & ROOM_DRAIN_LEFT) && ops->room_presence &&
            ops->room_presence(cs, &snapshot.link, XIAOTAI_CLOUD_SERVICE_LEFT) == XIAOTAI_ERR_BUSY)
            busy |= ROOM_DRAIN_LEFT;
        if ((snapshot.pending & ROOM_DRAIN_LEAVE) && ops->room_leave &&
            ops->room_leave(cs, &snapshot.link.room) == XIAOTAI_ERR_BUSY)
            busy |= ROOM_DRAIN_LEAVE;
    }
    return room_cleanup.finish(&snapshot, busy) ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

void room_clear(live_room_domain_t *room)
{
    room->mic = 0U;
    room->mic_request = ROOM_JOIN_REQUEST;
    xiaotai_live_wipe(room->local_password, sizeof room->local_password);
    memset(&room->active, 0, sizeof room->active);
    memset(room->session_id, 0, sizeof room->session_id);
    room->closed_during_join_count = 0U;
    room->closed_during_join_gen = 0U;
    memset(room->closed_during_join, 0, sizeof room->closed_during_join);
    xiaotai_mem_free(room->members);
    room->members = NULL;
    room->member_count = 0;
}

bool room_closed(const live_room_domain_t *room, const char *id)
{
    if (!id || !id[0]) return false;
    for (uint8_t i = 0U; i < room->closed_during_join_count && i < LIVE_ROOM_CLOSED_TRACK_CAP; ++i) {
        if (strcmp(room->closed_during_join[i], id) == 0) return true;
    }
    return false;
}

bool room_record_close(live_room_domain_t *room, const char *id, const char *pending, bool *teardown)
{
    if (pending[0]) {
        if (strcmp(pending, id)) return false;
        if (teardown) *teardown = true;
        return true;
    }
    if (!room_closed(room, id) && room->closed_during_join_count < LIVE_ROOM_CLOSED_TRACK_CAP) {
        char *slot = room->closed_during_join[room->closed_during_join_count++];
        room_cleanup.copy(slot, sizeof room->closed_during_join[0], id);
    }
    return true;
}

void live_sess_room_log(const char *stage, int err)
{
    XIAOTAI_LOGI("live_session", "room stage=%s err=%d", stage, err);
}

#if XIAOTAI_FEATURE_ROOM
static void activate_room(uint64_t rtc_gen)
{
    room_media_t snapshot;
    room_session.snapshot(&snapshot);
    const xiaotai_live_media_ops_t *mops = snapshot.media;
    const xiaotai_media_config_t mcfg = {
        .capture = true,
        .transmit = false, /* starts listening */
        .decode_audio = true,
        .playback = true,
        .video = XIAOTAI_VIDEO_OFF,
    };
    room_session.ring_stop();
    xiaotai_media_status_t mst = XIAOTAI_MEDIA_OK;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const xiaotai_media_audio_pair_t formats = {XIAOTAI_AUDIO_UP_PCMA_8K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET};
    mst = mops->prepare_audio ? mops->prepare_audio(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_CONTINUOUS,
                                                    XIAOTAI_H264_LIVE, formats) : XIAOTAI_MEDIA_UNSUPPORTED;
#else
    if (mops->prepare_profile) mst = mops->prepare_profile(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE);
#endif
    const bool prepared = mst == XIAOTAI_MEDIA_OK;
    if (prepared) {
        room_session.prepared(rtc_gen);
        if (mops->start) mst = mops->start(rtc_gen);
    }
    if (!prepared || mst == XIAOTAI_MEDIA_OK) room_session.ring_start();
    live_sess_room_log("media", mst);
    if (mst != XIAOTAI_MEDIA_OK) {
        room_session.fail(rtc_gen, "media", mst);
        return;
    }
    xiaotai_err_t err = room_session.pump(rtc_gen, LIVE_AUDIO_STREAM_ROOM, 0U);
    if (!err) {
        err = snapshot.cloud.ops.room_presence
            ? snapshot.cloud.ops.room_presence(snapshot.cloud.cs, &snapshot.link, XIAOTAI_CLOUD_SERVICE_JOINED)
            : XIAOTAI_ERR_NOT_SUPPORTED;
    }
    err = room_session.ready(rtc_gen, err);
    if (err) room_session.fail(rtc_gen, "presence", err);
}

static xiaotai_err_t read_members(uint64_t rtc)
{
    enum { MEMBER_LIMIT = 100 };
    room_cloud_t cloud;
    if (!room_session.members(rtc, &cloud) || !cloud.cs || !cloud.ops.room_member_read) return XIAOTAI_OK;
    /* Keep the published table until every row of the new revision is available. */
    xiaotai_ui_room_member_t *next = NULL;
    uint64_t revision = 0;
    uint16_t count = 0;
    for (uint16_t i = 0; ; ++i) {
        xiaotai_cloud_service_room_member m = {0};
        xiaotai_err_t e = cloud.ops.room_member_read(cloud.cs, rtc, revision, i, &m);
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
        room_cleanup.copy(next[i].name, sizeof next[i].name, m.name);
        next[i].speaking = m.speaking;
        if (i + 1 == count) break;
    }
    next = room_session.replace(rtc, next, count);
    xiaotai_mem_free(next);
    return XIAOTAI_OK;
}

void live_sess_room_refresh_members_owner(uint64_t rtc_gen)
{
    const xiaotai_err_t err = room_session.can_run(true, rtc_gen)
        ? read_members(rtc_gen) : XIAOTAI_ERR_INVALID_STATE;
    (void)room_session.later(true, rtc_gen, err);
}

room_ack_t room_acknowledge(live_room_domain_t *room, const xiaotai_cloud_service_rtc_signal *ev)
{
    if (ev->kind == XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT &&
        ev->request_id == ROOM_JOIN_REQUEST && room->phase == ROOM_JOINING) return ROOM_JOIN_ACK;
    if (ev->kind == XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT &&
        (room->mic & ROOM_MIC_PENDING) && ev->request_id == room->mic_request && room->phase == ROOM_ACTIVE) {
        room->mic &= ~ROOM_MIC_PENDING;
        return ROOM_MIC_ACK;
    }
    return ev->kind == XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED ? ROOM_MEMBERS_CHANGED : ROOM_NO_SIGNAL;
}

void live_sess_room_on_rtc_signal(const xiaotai_cloud_service_rtc_signal *ev)
{
    bool expired = false;
    const room_ack_t ack = room_session.take(ev, &expired);
    if (ack == ROOM_NO_SIGNAL) return;
    const bool joining = ack == ROOM_JOIN_ACK;
    const bool mic = ack == ROOM_MIC_ACK;
    const bool members = ack == ROOM_MEMBERS_CHANGED;

    if ((joining || mic) && (expired || ev->result)) {
        room_session.fail(ev->generation, joining ? "join" : "microphone",
                          expired ? XIAOTAI_ERR_TIMEOUT : ev->result);
    } else if (joining || members) {
        if (joining) activate_room(ev->generation);
        live_sess_room_refresh_members_owner(ev->generation);
    }

    room_session.leave_view();
}
#endif
