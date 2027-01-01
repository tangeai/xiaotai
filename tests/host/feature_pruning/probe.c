// SPDX-License-Identifier: MIT
#include "xiaotai/business_live.h"
#include "xiaotai/cloud_live.h"
#include "xiaotai/live_business.h"
#include "xiaotai/live_provider.h"
#include "xiaotai/net_api_live.h"
#include "xiaotai_http_host.h"

#include "../support/host_check.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    device = EXPECT_CALL || EXPECT_VIDEO_CALL,
    calls = device || EXPECT_WECHAT,
    video = EXPECT_LIVE_VIEW || EXPECT_VIDEO_CALL,
    rtc = calls || EXPECT_ROOM || EXPECT_AI_TALK || EXPECT_LIVE_VIEW,
    login = 5,
};

/* Hold the real UI queue at its owner boundary. Dispatch the queued
 * callbacks after reset to release copied feed events as stale work. */
static struct {
    void (*fn)(void *);
    void *ctx;
} jobs[64];
static unsigned posts;

xiaotai_err_t __wrap_xiaotai_run(void (*fn)(void *), void *ctx)
{
    assert(fn && posts < sizeof jobs / sizeof jobs[0]);
    jobs[posts].fn = fn;
    jobs[posts].ctx = ctx;
    ++posts;
    return XIAOTAI_OK;
}

static void unexpected_http(void *ctx, const xiaotai_http_host_request_t *request, xiaotai_http_host_reply_t *reply)
{
    (void)ctx;
    (void)request;
    (void)reply;
    abort();
}

static xiaotai_err_t network(xiaotai_live_network_t *out)
{
    *out = (xiaotai_live_network_t){.generation = 1, .up = true, .ipv4 = true};
    return XIAOTAI_OK;
}

static xiaotai_ui_snapshot_t snapshot(void)
{
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    return snap;
}

static void install_providers(xiaotai_cloud_service_session *session)
{
    const xiaotai_live_cloud_ops_t ops = xiaotai_live_cloud_ops_production();
    assert(ops.online_generation);
#define CHECK(field, expected) assert(!!ops.field == (expected))
    CHECK(ai_access, EXPECT_AI_TALK);
    CHECK(ai_role_id, EXPECT_AI_TALK);
    CHECK(rtc_send_command, EXPECT_AI_TALK);
    CHECK(call_info, device);
    CHECK(call_request, device);
    CHECK(call_cancel, device);
    CHECK(call_reject, device);
    CHECK(call_hangup, device);
    CHECK(voip_call, EXPECT_WECHAT);
    CHECK(voip_call_by_ref, EXPECT_WECHAT);
    CHECK(voip_access, EXPECT_WECHAT);
    CHECK(voip_cancel, EXPECT_WECHAT);
    CHECK(voip_reject, EXPECT_WECHAT);
    CHECK(wechat_contact_get, EXPECT_WECHAT);
    CHECK(match_peer, EXPECT_WECHAT);
    CHECK(room_join, EXPECT_ROOM);
    CHECK(room_assignment, EXPECT_ROOM);
    CHECK(room_create, EXPECT_ROOM);
    CHECK(room_connect, EXPECT_ROOM);
    CHECK(room_presence, EXPECT_ROOM);
    CHECK(room_leave, EXPECT_ROOM);
    CHECK(room_member_read, EXPECT_ROOM);
    CHECK(rtc_start, rtc);
    CHECK(rtc_connect, rtc);
    CHECK(rtc_subscribe_audio, rtc);
    CHECK(rtc_subscribe_video, video);
    CHECK(rtc_send, calls || EXPECT_ROOM);
#undef CHECK
    xiaotai_live_set_cloud(session, &ops);
    const xiaotai_live_media_ops_t media = xiaotai_live_media_ops_production();
    xiaotai_live_set_media(&media);
    live_set_video_caps((xiaotai_media_video_capabilities_t){
        .up_mask = 1U << XIAOTAI_VIDEO_H264, .down_mask = 1U << XIAOTAI_VIDEO_H264,
        .duplex_mask = xiaotai_video_duplex_bit(XIAOTAI_VIDEO_H264, XIAOTAI_VIDEO_H264), .screen_width = 320, .screen_height = 240,
    });
    assert(!xiaotai_live_refresh_net_snapshot());
    assert(!xiaotai_live_set_online(true, login));
    const xiaotai_cloud_service_peer_video peer = {XIAOTAI_CLOUD_SERVICE_CODEC_H264, XIAOTAI_CLOUD_SERVICE_CODEC_H264};
    const xiaotai_cloud_service_contact contacts[] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer", .name = "Device", .peer_video = peer},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "friend", .name = "Friend", .peer_video = peer},
    };
    const xiaotai_cloud_service_wechat_entry entry = {
        .ref = {{1, 1}}, .name = "Friend", .video_capable = true, .peer_video = peer,
    };
    assert(!live_contacts_commit(live_contacts_begin(login), contacts, 2, &entry, 1));
}

static void action(uint8_t id, uint64_t generation, bool enabled)
{
    xiaotai_ui_request_t req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof req, .action = id, .generation = generation,
    };
    if (id == XIAOTAI_UI_ROOM_JOIN_INVITE) memcpy(req.invite.code, "123456", sizeof req.invite.code);
    if (id == XIAOTAI_UI_ROOM_CREATE_PROTECTED) memcpy(req.invite.password, "1234", sizeof req.invite.password);
    const xiaotai_ui_snapshot_t before = snapshot();
    const unsigned queued = posts;
    const xiaotai_err_t expected = enabled ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED;
    assert(!!(before.actions & (UINT64_C(1) << id)) == enabled);
    assert(xiaotai_ui_post(&req) == expected);
    assert(posts == queued + enabled);
    assert(xiaotai_ui_post_external(&req) == expected);
    assert(posts == queued + 2U * enabled);
    const xiaotai_ui_snapshot_t after = snapshot();
    assert(!memcmp(&before, &after, sizeof before));
}

static void feeds(void)
{
    unsigned queued = posts;
    for (unsigned v = 0; v < 2; ++v) {
        const xiaotai_cloud_service_call_signal incoming = {
            .online_generation = login, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
            .caller_id = "peer", .room_id = "room", .video = v,
            .video_dir = v ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV : 0,
            .peer_video = {XIAOTAI_CLOUD_SERVICE_CODEC_H264, XIAOTAI_CLOUD_SERVICE_CODEC_H264},
        };
        const bool enabled = v ? EXPECT_VIDEO_CALL : EXPECT_CALL;
        assert(xiaotai_live_feed_call_signal(&incoming) == (enabled ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED));
        queued += enabled;
        assert(posts == queued);
    }
    const xiaotai_cloud_service_rtc_command_event command = {
        .generation = 7, .word = 0x2100, .size = 2, .data = "{}",
    };
    assert(xiaotai_live_feed_rtc_command(&command) == (EXPECT_AI_TALK ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED));
    assert(posts == queued + EXPECT_AI_TALK);
    const xiaotai_cloud_service_rtc_event ready = {.generation = 7, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY};
    assert(xiaotai_live_feed_rtc_event(&ready) == (rtc ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED));
    assert(posts == queued + EXPECT_AI_TALK + rtc);
}

int main(void)
{
    xiaotai_http_host_set_responder(unexpected_http, NULL, false);
    xiaotai_live_pump_t pump;
    assert(!xiaotai_net_live_pump_get(&pump));
    assert(!xiaotai_live_business_install(network, &pump));
    const xiaotai_live_config_t cfg = {.version = XIAOTAI_LIVE_CONFIG_VERSION, .size = sizeof cfg,
                                       .ring_timeout_ms = 1000, .answer_timeout_ms = 1000};
    assert(!xiaotai_live_register(&cfg));
    const xiaotai_cloud_service_session_options opts = {
        .override_base = "http://base.test", .bind_budget_ms = 10000, .cleanup_margin_ms = 1000,
    };
    xiaotai_cloud_service_session *session = NULL;
    assert(!xiaotai_cloud_service_session_create(&opts, &session));
    install_providers(session);
    const xiaotai_ui_snapshot_t before = snapshot();
    const uint64_t gen = before.contacts_generation;
    assert(gen && before.device_count == 1 && before.wechat_count == EXPECT_WECHAT);
    const uint64_t ticket = live_contacts_begin(login);
    assert(ticket && !posts);
    feeds();
    action(XIAOTAI_UI_AI_START, 0, EXPECT_AI_TALK);
    action(XIAOTAI_UI_ROOM_JOIN, 0, EXPECT_ROOM);
    action(XIAOTAI_UI_ROOM_JOIN_INVITE, 0, EXPECT_ROOM);
    action(XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0, EXPECT_ROOM);
    action(XIAOTAI_UI_ROOM_CREATE_OPEN, 0, EXPECT_ROOM);
    action(XIAOTAI_UI_ROOM_CREATE_PROTECTED, 0, EXPECT_ROOM);
    action(XIAOTAI_UI_ROOM_SYNC, 0, EXPECT_ROOM);
    action(XIAOTAI_UI_VIEW_OPEN, 0, EXPECT_LIVE_VIEW);
    action(XIAOTAI_UI_DIAL, gen, EXPECT_CALL);
    action(XIAOTAI_UI_WECHAT_AUDIO_DIAL, gen, EXPECT_WECHAT);
    action(XIAOTAI_UI_VIDEO_DIAL, gen, EXPECT_VIDEO_CALL);
    action(XIAOTAI_UI_DEVICE_VIDEO_SENDONLY, gen, EXPECT_VIDEO_CALL);
    action(XIAOTAI_UI_DEVICE_VIDEO_SENDRECV, gen, EXPECT_VIDEO_CALL);
    action(XIAOTAI_UI_WECHAT_VIDEO_DIAL, gen, EXPECT_WECHAT && EXPECT_VIDEO_CALL);
    action(XIAOTAI_UI_CONTACTS_REFRESH, 0, true);
    /* A structurally valid, nonzero session generation must be rejected
     * by the feature gate before the idle session's stale-target check. */
    if (!EXPECT_AI_TALK) {
        action(XIAOTAI_UI_AI_STOP, gen, false);
        action(XIAOTAI_UI_AI_INTERRUPT, gen, false);
        action(XIAOTAI_UI_AI_SUBMIT, gen, false);
    }
    if (!EXPECT_ROOM) {
        action(XIAOTAI_UI_ROOM_LEAVE, gen, false);
        action(XIAOTAI_UI_ROOM_TALK, gen, false);
        action(XIAOTAI_UI_ROOM_LISTEN, gen, false);
        action(XIAOTAI_UI_ROOM_DISCONNECT, gen, false);
    }
    if (!EXPECT_LIVE_VIEW) {
        action(XIAOTAI_UI_VIEW_CLOSE, gen, false);
        action(XIAOTAI_UI_VIEW_TALKBACK_STOP, gen, false);
    }
    if (!EXPECT_VIDEO_CALL) {
        action(XIAOTAI_UI_CALL_CAMERA_TOGGLE, gen, false);
        action(XIAOTAI_UI_CALL_VIDEO_ROTATE, gen, false);
    }
    if (!calls) {
        action(XIAOTAI_UI_ANSWER, gen, false);
        action(XIAOTAI_UI_REJECT, gen, false);
        action(XIAOTAI_UI_HANGUP, gen, false);
        action(XIAOTAI_UI_CALL_MIC_TOGGLE, gen, false);
    }
    const xiaotai_ui_snapshot_t after = snapshot();
    assert(!memcmp(&before, &after, sizeof before));
    assert(live_contacts_begin(login) == ticket + 1);
    live_contacts_cancel();
    printf("actions=%llu posts=%u generation=%llu\n", (unsigned long long)after.actions, posts,
           (unsigned long long)gen);
    xiaotai_live_reset();
    const unsigned scheduled = posts;
    for (unsigned i = 0; i < scheduled; ++i) jobs[i].fn(jobs[i].ctx);
    assert(posts == scheduled);
    assert(!xiaotai_cloud_service_session_destroy(&session));

    /* Exercise the real composition descriptors and pre-start rollback. */
    const xiaotai_cloud_live_input_t input = {.url = "http://base.test"};
    xiaotai_module_t identity, live;
    assert(!xiaotai_cloud_live_begin(NULL));
    assert(!xiaotai_cloud_live_prepare(&input, &identity, &live));
    assert(!strcmp(identity.name, "identity") && !strcmp(live.name, "live"));
    assert(!xiaotai_cloud_live_finish(XIAOTAI_FAIL));
    assert(xiaotai_cloud_live_health().startup == XIAOTAI_CLOUD_LIVE_FAILED);
    xiaotai_live_start_reset();
    assert(xiaotai_cloud_live_health().startup == XIAOTAI_CLOUD_LIVE_PENDING);
    return 0;
}
