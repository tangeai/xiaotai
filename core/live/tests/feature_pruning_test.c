// SPDX-License-Identifier: MIT
#include "live_session_internal.h"
#include "xiaotai/ai_chat.h"
#include "xiaotai/call.h"
#include "xiaotai/intercom.h"
#include "xiaotai/board_ops.h"

#include "../../../tests/host/support/host_check.h"
#include <string.h>

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return NULL; }

/* Stop at the queue boundary. Enabled starts must reach it, disabled
 * requests must never get here, including through the owner recheck. */
static unsigned posts;

xiaotai_err_t __wrap_xiaotai_run(void (*fn)(void *), void *ctx)
{
    (void)fn;
    (void)ctx;
    ++posts;
    return XIAOTAI_ERR_BUSY;
}

xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *task)
{
    (void)cfg;
    (void)task;
    assert(0);
    return XIAOTAI_FAIL;
}

xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t ms, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    (void)ms;
    (void)fn;
    (void)ctx;
    (void)id;
    assert(0);
    return XIAOTAI_FAIL;
}

xiaotai_err_t __wrap_xiaotai_lease_request(const xiaotai_lease_request_t *req, xiaotai_lease_key_t *out)
{
    (void)req;
    (void)out;
    assert(0);
    return XIAOTAI_FAIL;
}

static xiaotai_ui_snapshot_t snapshot(void)
{
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    assert(!xiaotai_ui_snapshot(&snap));
    return snap;
}

static void check_action(uint8_t action, uint64_t gen, bool enabled)
{
    xiaotai_ui_request_t req = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof req,
                                .action = action, .generation = gen};
    const unsigned queued = posts;
    const xiaotai_ui_snapshot_t before = snapshot();
    if (enabled) {
        assert(before.actions & (UINT64_C(1) << action));
        assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_BUSY);
        assert(posts == queued + 1);
        return;
    }
    assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_ui_post_external(&req) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!(before.actions & (UINT64_C(1) << action)));
    live_session_dispatch_request(&req, false);
    req.reserved[0] = 1;
    assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_INVALID_ARG);
    req.size--;
    assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_INVALID_SIZE);
    const xiaotai_ui_snapshot_t after = snapshot();
    assert(!memcmp(&before, &after, sizeof before));
    assert(posts == queued && !g_live.q_count);
}

static void check_providers(void)
{
    const xiaotai_live_cloud_ops_t ops = xiaotai_live_cloud_ops_production();
    assert(!!g_live_audio_gate.hold == !!CORE_RTC);
    assert(!!g_live_audio_gate.resume == !!CORE_RTC);
    const bool device = XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_VIDEO_CALL;
    assert(!!ops.ai_access == XIAOTAI_FEATURE_AI_TALK);
    assert(!!ops.room_join == XIAOTAI_FEATURE_ROOM);
    assert(!!ops.call_request == device);
    assert(!!ops.voip_call == XIAOTAI_FEATURE_WECHAT);
    assert(!!ops.wechat_contact_get == XIAOTAI_FEATURE_WECHAT);
    assert(!!ops.rtc_subscribe_video == (XIAOTAI_FEATURE_VIDEO_CALL || XIAOTAI_FEATURE_LIVE_VIEW));
    assert(ops.online_generation);
    if (!XIAOTAI_FEATURE_AI_TALK) {
        const xiaotai_cloud_service_rtc_command_event command = {0};
        assert(xiaotai_live_feed_rtc_command(&command) == XIAOTAI_ERR_NOT_SUPPORTED);
        assert(xiaotai_ai_chat_listen() == XIAOTAI_ERR_NOT_SUPPORTED);
    }
    if (!device) {
        const xiaotai_cloud_service_call_signal signal = {0};
        uint32_t session = 123;
        assert(xiaotai_live_feed_call_signal(&signal) == XIAOTAI_ERR_NOT_SUPPORTED);
        assert(xiaotai_call_dial("peer", &session) == XIAOTAI_ERR_NOT_SUPPORTED && session == 123);
    }
    if (!XIAOTAI_FEATURE_WECHAT)
        assert(xiaotai_live_set_wechat_entries(NULL, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    if (!XIAOTAI_FEATURE_ROOM)
        assert(xiaotai_intercom_join("room") == XIAOTAI_ERR_NOT_SUPPORTED);
    if (!XIAOTAI_FEATURE_VIDEO_CALL) {
        const xiaotai_cloud_service_call_signal signal = {.kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .video = true};
        assert(xiaotai_live_feed_call_signal(&signal) == XIAOTAI_ERR_NOT_SUPPORTED);
        const xiaotai_call_video_t frame = {0};
        assert(xiaotai_call_send_video(&frame) == XIAOTAI_ERR_NOT_SUPPORTED);
        assert(xiaotai_call_request_key() == XIAOTAI_ERR_NOT_SUPPORTED);
    }
}

static void check_contact_video(void)
{
    const xiaotai_ui_snapshot_t snap = snapshot();
    const uint8_t expected = XIAOTAI_FEATURE_VIDEO_CALL ? XIAOTAI_UI_CALL_VIDEO_SENDRECV : XIAOTAI_UI_CALL_VIDEO_NONE;
    xiaotai_ui_contact_t device;
    assert(!xiaotai_ui_contact(snap.contacts_generation, 0, &device));
    if (XIAOTAI_FEATURE_WECHAT) {
        xiaotai_ui_wechat_contact_t wechat;
        assert(!xiaotai_ui_wechat_contact(snap.wechat_contacts_revision, 0, &wechat));
        assert(wechat.video_capable == XIAOTAI_FEATURE_VIDEO_CALL);
        assert(wechat.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] == expected);
    }
    assert(device.video_dir == expected);
}

static void check_disabled_incoming(bool video)
{
    const xiaotai_cloud_service_call_signal signal = {
        .online_generation = 5, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .caller_id = "peer", .room_id = "room", .video = video,
        .video_dir = video ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV : 0,
        .peer_video = {XIAOTAI_CLOUD_SERVICE_CODEC_H264, XIAOTAI_CLOUD_SERVICE_CODEC_H264},
    };
    const unsigned queued = posts;
    const uint64_t next = g_live.next_gen;
    const xiaotai_ui_snapshot_t before = snapshot();
    assert(xiaotai_live_feed_call_signal(&signal) == XIAOTAI_ERR_NOT_SUPPORTED);
    live_session_on_call_signal(&signal);
    const xiaotai_ui_snapshot_t after = snapshot();
    assert(!memcmp(&before, &after, sizeof before));
    assert(g_live.next_gen == next && posts == queued && !g_live.q_count);
}

static unsigned dials, starts, answer_attempts;

static xiaotai_err_t answer_rtc(xiaotai_cloud_service_session *session, xiaotai_cloud_service_rtc_mode mode,
                                uint64_t generation)
{
    assert(session && generation && mode == XIAOTAI_CLOUD_SERVICE_RTC_DIAL);
    return ++answer_attempts == 1 ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

/* An incoming device call waits for the previous hangup, then retries a busy RTC start. */
static void check_answer_retry(void)
{
    if (!CORE_DEVICE_CALL) return;
    const xiaotai_live_cloud_ops_t ops = {.rtc_start = answer_rtc};
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(void *)&answer_attempts, &ops);
    live_lock_acquire();
    const uint64_t gen = live_alloc_gen_locked();
    live_view_ring_locked(gen, !XIAOTAI_FEATURE_CALL, false);
    assert(live_view_call_step_locked(CALL_ACCEPT));
    g_live.call.handover_gen = gen;
    g_live.call.lease.active = g_live.call.lease.granted = true;
    g_live.call.answer_deadline_us = xiaotai_time_us() + 5000000;
    g_live_variant.notices[0].lane = LIVE_NOTICE_END;
    g_live.call.notice_count = 1;
    live_lock_release();

    live_session_on_handover_complete(gen, XIAOTAI_OK);
    assert(!answer_attempts && g_live.call.access_retry_gen == gen);
    live_lock_acquire();
    g_live.call.notice_count = 0;
    live_lock_release();
    live_sess_retry_voip_access_owner();
    assert(answer_attempts == 1 && snapshot().call.state == XIAOTAI_UI_CALL_ANSWERING);
    live_sess_retry_voip_access_owner();
    assert(answer_attempts == 2 && snapshot().call.state == XIAOTAI_UI_CALL_CONNECTING);
    assert(!g_live.call.access_retry_gen);
}

static xiaotai_err_t dial_peer(xiaotai_cloud_service_session *session, const char *peer, bool video,
                               char *room, size_t capacity)
{
    assert(session && !strcmp(peer, "peer") && video == !XIAOTAI_FEATURE_CALL);
    assert(capacity >= sizeof "room");
    memcpy(room, "room", sizeof "room");
    ++dials;
    return XIAOTAI_OK;
}

static xiaotai_err_t start_rtc(xiaotai_cloud_service_session *session, xiaotai_cloud_service_rtc_mode mode,
                               uint64_t generation)
{
    assert(session && generation == 7);
    assert(mode == (CORE_DEVICE_CALL ? XIAOTAI_CLOUD_SERVICE_RTC_LISTEN : XIAOTAI_CLOUD_SERVICE_RTC_DIAL));
    ++starts;
    return XIAOTAI_OK;
}

/* Dial and room transport retries share the AI worker even on products
 * without AI. Supply the state normally published after lease acquisition. */
static void check_shared_dispatch(void)
{
    if (!CORE_DEVICE_CALL && !XIAOTAI_FEATURE_ROOM) return;
    xiaotai_cloud_service_session *session = (xiaotai_cloud_service_session *)(void *)&starts;
    const xiaotai_live_cloud_ops_t ops = {.call_request = dial_peer, .rtc_start = start_rtc};
    xiaotai_live_set_cloud(session, &ops);
    assert(!xiaotai_live_set_online(true, 5));
    live_lock_acquire();
    if (CORE_DEVICE_CALL) {
        live_view_dial_locked(6, !XIAOTAI_FEATURE_CALL, false);
        g_live.call.online = 5;
        g_live.call.rtc_gen = 7;
        g_live.ai.target = AI_INFLIGHT;
    } else {
        assert(live_view_room_step_locked(ROOM_START));
        g_live.fg_rtc_gen = 7;
    }
    live_lock_release();
    if (CORE_DEVICE_CALL) {
        live_ai_io_op_t op = {.kind = LIVE_CALL_DIAL, .biz_gen = 6, .online_gen = 5, .cs = session,
                              .cops = ops, .video = !XIAOTAI_FEATURE_CALL, .handoff.peer_id = "peer"};
        live_sess_ai_exec_io_op(&op);
        assert(dials == 1 && g_live.ai.target == AI_READY);
    }
    live_sess_start_target_rtc_owner(7);
    assert(starts == 1);
    if (CORE_DEVICE_CALL) live_sess_finish_call_owner(6, XIAOTAI_UI_LOCAL_HANGUP, false);
}

int main(void)
{
    const xiaotai_live_config_t cfg = {.version = XIAOTAI_LIVE_CONFIG_VERSION, .size = sizeof cfg,
                                       .ring_timeout_ms = 1000, .answer_timeout_ms = 1000};
    assert(!xiaotai_live_register(&cfg));
    const xiaotai_cloud_service_peer_video peer = {XIAOTAI_CLOUD_SERVICE_CODEC_H264, XIAOTAI_CLOUD_SERVICE_CODEC_H264};
    const xiaotai_cloud_service_contact contacts[] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer", .name = "Device", .peer_video = peer},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "friend", .name = "Friend", .peer_video = peer},
    };
    assert(!xiaotai_live_set_contacts(contacts, 2));
    const xiaotai_ui_snapshot_t snap = snapshot();
    if (!XIAOTAI_FEATURE_LIVE_VIEW) {
        assert(!posts && !g_live.view.reconcile_needed);
        live_lock_acquire();
        live_promote_passive_inbound_locked(1);
        assert(live_lock_try_acquire());
        live_lock_release();
    }
    check_action(XIAOTAI_UI_AI_START, 0, XIAOTAI_FEATURE_AI_TALK);
    check_action(XIAOTAI_UI_ROOM_JOIN, 0, XIAOTAI_FEATURE_ROOM);
    check_action(XIAOTAI_UI_VIEW_OPEN, 0, XIAOTAI_FEATURE_LIVE_VIEW);
    check_action(XIAOTAI_UI_DIAL, snap.contacts_generation, XIAOTAI_FEATURE_CALL);
    check_action(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap.contacts_generation, XIAOTAI_FEATURE_WECHAT);
    check_action(XIAOTAI_UI_CONTACTS_REFRESH, 0, true);
    assert(snap.device_count == 1 && snap.wechat_count == XIAOTAI_FEATURE_WECHAT);
    if (!XIAOTAI_FEATURE_VIDEO_CALL) {
        check_action(XIAOTAI_UI_VIDEO_DIAL, 1, false);
        check_action(XIAOTAI_UI_DEVICE_VIDEO_SENDONLY, 1, false);
        check_action(XIAOTAI_UI_DEVICE_VIDEO_SENDRECV, 1, false);
        check_action(XIAOTAI_UI_CALL_CAMERA_TOGGLE, 1, false);
        check_action(XIAOTAI_UI_CALL_VIDEO_ROTATE, 1, false);
    }
    if (!XIAOTAI_FEATURE_VIDEO_CALL || !XIAOTAI_FEATURE_WECHAT)
        check_action(XIAOTAI_UI_WECHAT_VIDEO_DIAL, 1, false);
    if (!XIAOTAI_FEATURE_AI_TALK) {
        check_action(XIAOTAI_UI_AI_STOP, 1, false);
        check_action(XIAOTAI_UI_AI_INTERRUPT, 1, false);
        check_action(XIAOTAI_UI_AI_SUBMIT, 1, false);
    }
    if (!XIAOTAI_FEATURE_ROOM) {
        check_action(XIAOTAI_UI_ROOM_SYNC, 0, false);
        check_action(XIAOTAI_UI_ROOM_TALK, 1, false);
        check_action(XIAOTAI_UI_ROOM_LEAVE, 1, false);
    }
    if (!XIAOTAI_FEATURE_LIVE_VIEW) check_action(XIAOTAI_UI_VIEW_CLOSE, 1, false);
    if (!CORE_ANY_CALL) check_action(XIAOTAI_UI_ANSWER, 1, false);
    check_providers();
    assert(!xiaotai_live_set_online(true, 5));
    live_set_video_caps((xiaotai_media_video_capabilities_t){
        .up_mask = 1U << XIAOTAI_VIDEO_H264, .down_mask = 1U << XIAOTAI_VIDEO_H264,
        .duplex_mask = xiaotai_video_duplex_bit(XIAOTAI_VIDEO_H264, XIAOTAI_VIDEO_H264), .screen_width = 320, .screen_height = 240,
    });
    assert(!xiaotai_live_set_contacts(contacts, 2));
    check_contact_video();
    if (!XIAOTAI_FEATURE_VIDEO_CALL) check_disabled_incoming(true);
    if (!XIAOTAI_FEATURE_CALL) check_disabled_incoming(false);
    check_shared_dispatch();
    check_answer_retry();
    return 0;
}
