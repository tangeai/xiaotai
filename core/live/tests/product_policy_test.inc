// SPDX-License-Identifier: MIT
#include "xiaotai_selected_policy.h"

static const xiaotai_product_policy_t companion = {
    .call_policy = {.has_ring_timeout_s = true, .ring_timeout_s = 30},
};
static const xiaotai_product_policy_t doorbell = {
    .call_policy = {.answer_mode = XIAOTAI_ANSWER_ALWAYS_AUTO, .camera_permit = XIAOTAI_CAMERA_PERMIT_AUTO,
                    .video_mismatch = XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO,
                    .busy_policy = XIAOTAI_BUSY_PREEMPT_BY_PRIORITY, .has_ring_timeout_s = true, .ring_timeout_s = 60},
    .interaction.voice.enabled_mode = XIAOTAI_POLICY_DISABLED,
};
static const xiaotai_product_policy_t care = {
    .call_policy = {.answer_mode = XIAOTAI_ANSWER_WHITELIST_AUTO, .auto_answer_delay_s = 3,
                    .camera_permit = XIAOTAI_CAMERA_PERMIT_WHITELIST_AUTO,
                    .busy_policy = XIAOTAI_BUSY_PREEMPT_BY_PRIORITY, .has_ring_timeout_s = true, .ring_timeout_s = 45},
    .interaction.voice = {.enabled_mode = XIAOTAI_POLICY_ENABLED,
                          .allowed_intents_mask = XIAOTAI_VOICE_INTENT_CALL_HANGUP,
                          .forbidden_intents_mask = XIAOTAI_VOICE_INTENT_CALL_CONTACT,
                          .custom_skills_passthrough = true},
};
const xiaotai_product_policy_t *test_product;

static void policy_boot(const xiaotai_product_policy_t *policy, bool video)
{
    xiaotai_live_reset();
    xiaotai_framework_reset();
    test_product = policy;
    ai313_setup(video);
}

static void policy_ring(const char *peer, bool video)
{
    xiaotai_cloud_service_call_signal sig = {
        .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "policy", .video = video, .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV,
        .peer_video = matching_peer(),
    };
    strcpy(sig.caller_id, peer);
    assert(!xiaotai_live_feed_call_signal(&sig));
    settle();
}

static void check_video_admission(bool wechat, bool fallback, bool lose_video)
{
    static const xiaotai_product_policy_t reject = {0};
    static const xiaotai_product_policy_t audio = {
        .call_policy.video_mismatch = XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO};
    policy_boot(fallback ? &audio : &reject, lose_video);
    install_extensions(&g_cloud);
    const uint64_t before = last_tone;
    const uint64_t answer = UINT64_C(1) << XIAOTAI_UI_ANSWER;
    call_resources = 0;
    xiaotai_cloud_service_voip_signal video = {
        .online_gen = 1, .kind = XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, .ref = {{1, 91}},
        .video = true, .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY,
        .bridge_up = XIAOTAI_CLOUD_SERVICE_CODEC_H264};
    if (wechat) {
        valid_invite = video.ref.opaque[1];
        assert(!xiaotai_run(wx_job, &video));
        settle();
    } else {
        policy_ring("visitor", true);
    }
    const xiaotai_ui_snapshot_t ring = snap_now();
    if (lose_video || fallback) {
        assert(ring.call.state == XIAOTAI_UI_CALL_RINGING && ring.call.ringing && (ring.actions & answer));
        assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE && !wx_reject_count && !g_cloud.call_reject_calls);
        assert(ring.call.video == lose_video && (ring.call.video_dir != XIAOTAI_UI_CALL_VIDEO_NONE) == lose_video);
        assert(ring.call_video_dir == ring.call.video_dir && !call_resources);
        /* Losing the camera requires revalidation. Gaining it cannot upgrade a voice invitation. */
        live_set_video_caps((xiaotai_media_video_capabilities_t){.up_mask = lose_video ? 0 : 1U << XIAOTAI_VIDEO_H264});
        if (wechat) {
            assert(!xiaotai_run(wx_job, &video));
            settle();
            assert(valid_invite == video.ref.opaque[1]);
        } else {
            policy_ring("visitor", true);
        }
        const xiaotai_ui_snapshot_t repeated = snap_now();
        assert(!wx_reject_count && !g_cloud.call_reject_calls && repeated.call.generation == ring.call.generation);
        assert(repeated.call.video == ring.call.video && repeated.call.video_dir == ring.call.video_dir);
        view_post(XIAOTAI_UI_ANSWER, ring.call.generation);
    } else {
        assert(ring.call.state == XIAOTAI_UI_CALL_IDLE && !ring.call.ringing && !(ring.actions & answer));
        assert(last_tone == before);
    }
    if (!fallback) {
        assert(call_idle() && !tone && !call_resources && xiaotai_lease_idle());
        assert(!g_cloud.rtc_start_calls && !g_media.prepare_calls && !g_cloud.call_info_calls);
        if (wechat) {
            assert(wx_reject_count == 1 && !valid_invite && wx_reject_reason == XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED);
        } else {
            assert(g_cloud.call_reject_calls == 1 && !strcmp(g_cloud.last_rejected_room, "policy"));
        }
        return;
    }
    assert(!wx_reject_count && !g_cloud.call_reject_calls && g_cloud.last_rtc_gen);
    if (wechat) feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    const xiaotai_ui_snapshot_t talking = snap_now();
    assert(talking.call.state == XIAOTAI_UI_CALL_TALKING && !talking.call.video && !talking.call.video_dir);
    assert(!talking.call_video_dir && !tone && g_media.start_calls && !g_media.prepared && !g_media.down && !sub_video);
    assert(!(call_resources & (XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_SCREEN)));
    closed_event(g_cloud.last_rtc_gen);
}

static void test_policy_video(void)
{
    for (unsigned wechat = 0; wechat < 2; ++wechat) {
        check_video_admission(wechat, true, false);
        check_video_admission(wechat, false, false);
        check_video_admission(wechat, false, true);
        check_video_admission(wechat, true, true);
    }
}

static void test_policy_calls(void)
{
    test_policy_video();
    const unsigned invalid_seconds[] = {0, 4, 181};
    xiaotai_product_policy_t invalid = companion;
    for (size_t i = 0; i < sizeof invalid_seconds / sizeof *invalid_seconds; ++i) {
        invalid.call_policy.ring_timeout_s = invalid_seconds[i];
        policy_boot(&invalid, false);
        assert(g_live.config.ring_timeout_ms == 30000);
    }
    policy_boot(&companion, false);
    policy_ring("dev-living", false);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    assert(g_live.config.ring_timeout_ms == 30000);
    static const xiaotai_product_policy_t limited = {
        .call_policy = {.answer_mode = XIAOTAI_ANSWER_ALWAYS_AUTO},
    };
    policy_boot(&limited, true);
    policy_ring("visitor", true);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && !g_cloud.last_rtc_gen);
    policy_boot(&limited, false);
    (void)ai313_start_active_ai();
    policy_ring("visitor", false);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    policy_boot(&doorbell, false);
    (void)ai313_start_active_ai();
    policy_ring("visitor", true);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && !snap_now().call.video);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && g_live.config.ring_timeout_ms == 60000);
    policy_boot(&doorbell, true);
    policy_ring("visitor", true);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && snap_now().call.video_dir);
    policy_boot(&care, true);
    policy_ring("DEV-LIVING", true);
    xiaotai_delay_ms(3100);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    policy_boot(&care, true);
    xiaotai_cloud_service_voip_signal sig = {.online_gen = 1, .kind = XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING,
        .ref = {{1, 22}}, .name = "妈妈", .video = true, .peer_video = matching_peer(),
        .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV};
    assert(!xiaotai_run(wx_job, &sig));
    settle();
    xiaotai_delay_ms(3100);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && !g_cloud.last_rtc_gen);
    policy_boot(&care, true);
    policy_ring("dev-living", true);
    const xiaotai_cloud_service_contact_stats empty = {0};
    assert(!xiaotai_live_set_book(NULL, 0, &empty));
    xiaotai_delay_ms(3100);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && !g_cloud.last_rtc_gen);
    policy_boot(&care, true);
    policy_ring("dev-living", true);
    assert(g_live.config.ring_timeout_ms == 45000 && snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    xiaotai_delay_ms(2800);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    xiaotai_delay_ms(350);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && snap_now().call.video_dir);
}

static void test_policy_standby(void)
{
    static const xiaotai_product_policy_t limited = {
        .call_policy = {.answer_mode = XIAOTAI_ANSWER_ALWAYS_AUTO, .busy_policy = XIAOTAI_BUSY_REJECT},
    };
    /* A high-priority foreground view must not raise idle listening to
     * the same priority when a call is the last custom-ranked domain. */
    static const xiaotai_priority_t view_first[] = {{"view", 7}, {"call", 2}, {NULL, 0}};
    policy_priorities = view_first;
    test_product = &limited;
    boot_env(3000, 1500);
    policy_priorities = NULL;
    g_cloud.auto_rtc_connect = false;
    const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .delivery = XIAOTAI_UI_DELIVERY_CONFIRMED};
    assert(!xiaotai_live_set_binding(&bound));
    settle();
    assert(listening() && !xiaotai_lease_idle() && view_resources == XIAOTAI_RESOURCE_LINK);
    g_cloud.auto_rtc_connect = true;
    policy_ring("visitor", false);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && !listening());
    policy_boot(&limited, false);
    (void)ai313_start_active_ai();
    policy_ring("visitor", false);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
}

typedef enum { ROOM_ANSWER, ROOM_REJECT, ROOM_TIMEOUT, ROOM_WITHDRAW, ROOM_ANSWER_BUSY } room_call_result_t;

static void check_room_continues(uint64_t generation, bool speaking)
{
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.room.state == XIAOTAI_UI_SESSION_ACTIVE && s.room.generation == generation);
    assert(!strcmp(s.room_code, "412345") && s.ptt == speaking && g_media.last_transmit == speaking);
    assert(g_cloud.renewing && !g_cloud.left_calls && !g_cloud.room_leave_calls && !g_media.stop_calls);
}

static void room_incoming(bool wechat, bool speaking, room_call_result_t result)
{
    test_product = &companion;
    boot_env(30000, 1500);
    install_extensions(&g_cloud);
    assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_BOUND, .generation = 1}));
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .assigned = true, .version = 1, .id = "interrupted", .code = "412345"};
    view_post(XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0);
    join_ack();
    const uint64_t room = snap_now().room.generation;
    if (speaking) {
        view_post(XIAOTAI_UI_ROOM_TALK, room);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT, 2, XIAOTAI_OK, NULL);
    }
    if (wechat) wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 46);
    else policy_ring("visitor", false);
    const xiaotai_ui_snapshot_t ring = snap_now();
    assert(ring.call.state == XIAOTAI_UI_CALL_RINGING && ring.call_is_wechat == wechat);
    check_room_continues(room, speaking);
    if (result == ROOM_ANSWER || result == ROOM_ANSWER_BUSY) {
        const unsigned captures = g_media.capture_calls;
        if (result == ROOM_ANSWER_BUSY) atomic_store(&g_cloud.business_held, true);
        view_post(XIAOTAI_UI_ANSWER, ring.call.generation);
        if (result == ROOM_ANSWER_BUSY) {
            live_lock_acquire();
            assert(g_live.room.drain == ROOM_DRAIN_LEFT);
            live_lock_release();
            atomic_store(&g_cloud.business_held, false);
            pass_ms(LIVE_RTC_DRAIN_RETRY_MS + 1U);
        }
        if (wechat) feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        assert(call_talking() && !room_open() && !snap_now().ptt);
        assert(g_media.capture_calls > captures && !g_media.last_transmit);
        assert(g_cloud.left_calls == 1 && !g_cloud.renewing);
        assert(g_cloud.room_leave_calls == 0);
        assert(!strcmp(snap_now().room_code, "412345"));
        return;
    }
    if (result == ROOM_REJECT) view_post(XIAOTAI_UI_REJECT, ring.call.generation);
    else if (result == ROOM_TIMEOUT) pass_ms(30001);
    else if (wechat) wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED, 0, 46);
    else {
        const xiaotai_cloud_service_call_signal cancel = {
            .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, .room_id = "policy"};
        assert(!xiaotai_live_feed_call_signal(&cancel));
        settle();
    }
    assert(call_idle() && snap_now().call.end_reason == (result == ROOM_REJECT ? XIAOTAI_UI_LOCAL_REJECT :
           result == ROOM_TIMEOUT ? XIAOTAI_UI_RING_TIMEOUT : XIAOTAI_UI_PEER_CANCEL));
    check_room_continues(room, speaking);
}

static void hang_up_without_resume(void)
{
    const unsigned starts = g_media.start_calls;
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(call_idle() && !room_open() && !snap_now().ptt && !g_media.last_transmit);
    assert(g_media.start_calls == starts && !g_live.call.resume_online && !g_live.call.resume_room.id[0]);
    assert(g_cloud.left_calls == 1 && !g_cloud.room_leave_calls);
}

static void test_room_call_policy(void)
{
    for (unsigned wechat = 0; wechat < 2; ++wechat) {
        for (unsigned speaking = 0; speaking < 2; ++speaking) {
            for (room_call_result_t result = ROOM_ANSWER; result <= ROOM_WITHDRAW; ++result) {
                room_incoming(wechat, speaking, result);
                if (result == ROOM_ANSWER) {
                    hang_up_without_resume();
                    assert(g_cloud.room_assignment_calls == 1 && !strcmp(snap_now().room_code, "412345"));
                    view_post(XIAOTAI_UI_ROOM_SYNC, 0);
                    assert(g_cloud.room_assignment_calls == 2 && !strcmp(snap_now().room_code, "412345"));
                    view_post(XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0);
                    join_ack();
                    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE && !snap_now().ptt);
                    assert(!g_media.last_transmit && !g_cloud.room_create_calls && !g_cloud.room_leave_calls);
                }
                view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
                assert(!room_open() && !snap_now().room_code[0] && g_cloud.room_leave_calls == 1);
            }
        }
    }

    xiaotai_cloud_service_room_signal sig = {.online_generation = 1, .assignment_version = 2,
        .kind = XIAOTAI_CLOUD_SERVICE_ROOM_ASSIGNMENT_CHANGED, .room_id = "replacement"};
    room_incoming(false, false, ROOM_ANSWER_BUSY);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .assigned = true, .version = 2, .id = "replacement", .code = "654321"};
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(call_talking() && !strcmp(snap_now().room_code, "654321"));
    hang_up_without_resume();
    assert(!strcmp(snap_now().room_code, "654321"));

    room_incoming(true, true, ROOM_ANSWER);
    sig.kind = XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED;
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(!strcmp(snap_now().room_code, "412345"));
    strcpy(sig.room_id, "interrupted");
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(call_talking() && !snap_now().room_code[0]);
    hang_up_without_resume();
    /* The assignment query still returns the old version. */
    view_post(XIAOTAI_UI_ROOM_SYNC, 0);
    assert(!snap_now().room_code[0]);

    room_incoming(false, true, ROOM_ANSWER);
    assert(!xiaotai_run(remote_unbind_owner, NULL));
    settle();
    assert(call_idle() && !room_open() && !snap_now().room_code[0] && !g_cloud.room_leave_calls);
}

typedef enum { RESUME_READY, RESUME_UNBOUND, RESUME_NO_CONNECT } resume_case_t;

static void test_policy_room(resume_case_t scenario)
{
    static const xiaotai_product_policy_t resume = {
        .call_policy = {.answer_mode = XIAOTAI_ANSWER_ALWAYS_AUTO,
                        .busy_policy = XIAOTAI_BUSY_PREEMPT_BY_PRIORITY, .resume_room_after_call = true},
    };
    test_product = &resume;
    boot_env(3000, 1000);
    const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 1};
    if (scenario != RESUME_UNBOUND) assert(!xiaotai_live_set_binding(&bound));
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .assigned = true, .version = 1, .id = "interrupted", .code = "412345"};
    view_post(XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0);
    join_ack();
    policy_ring("visitor", false);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(!g_cloud.room_leave_calls && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    if (scenario == RESUME_NO_CONNECT) {
        xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
        ops.room_connect = NULL;
        xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)1, &ops);
    }
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    settle();
    assert(g_cloud.room_assignment_calls == 1 && !g_cloud.room_create_calls);
    assert(!g_live.call.resume_online && !g_live.call.resume_room.id[0]);
    if (scenario != RESUME_READY) {
        if (scenario == RESUME_NO_CONNECT)
            xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)1, &k_fake_cloud_ops);
        assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
        view_post(XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0);
        assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
        const xiaotai_cloud_service_call_signal cancel = {
            .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, .room_id = "interrupted"};
        assert(!xiaotai_live_feed_call_signal(&cancel));
        settle();
        assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
        return;
    }
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
}

static void test_policy_voice(void)
{
    const char *end = "{\"jsonrpc\":\"2.0\",\"id\":\"end\",\"method\":\"device_action\","
                      "\"params\":{\"name\":\"call_hangup\",\"arguments\":{}}}";
    const xiaotai_product_policy_t *profiles[] = {&companion, &care};
    for (unsigned i = 0; i < 2; ++i) {
        policy_boot(profiles[i], false);
        policy_ring("visitor", false);
        xiaotai_ui_request_t answer = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
        assert(!xiaotai_ui_post(&answer));
        settle();
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        feed_ai(g_cloud.last_rtc_gen + 1, end);
        settle();
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        feed_ai(g_cloud.last_rtc_gen, end);
        settle();
        assert(snap_now().call.state == (i ? XIAOTAI_UI_CALL_IDLE : XIAOTAI_UI_CALL_TALKING));
    }
    policy_boot(&care, false);
    const uint64_t rtc = ai313_start_active_ai();
    feed_ai(rtc, "{\"jsonrpc\":\"2.0\",\"id\":\"skill\",\"method\":\"device_action\","
                 "\"params\":{\"name\":\"read_message\",\"arguments\":{}}}");
    settle();
    assert(skills == 1);
    feed_ai(rtc, "{\"jsonrpc\":\"2.0\",\"id\":\"call\",\"method\":\"device_action\","
                 "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    settle();
    assert(strstr(g_cloud.last_cmd_payload, "forbidden") && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
}

static const xiaotai_priority_t doorbell_order[] = {
    {"call", 5}, {"view", 4}, {"room", 3}, {"ai", 2}, {NULL, 0},
};
static const xiaotai_priority_t view_order[] = {
    {"view", 7}, {"room", 4}, {"ai", 3}, {"call", 2}, {NULL, 0},
};

static void boot_listener(const xiaotai_product_policy_t *policy, const xiaotai_priority_t *order, bool video)
{
    xiaotai_live_reset();
    xiaotai_framework_reset();
    policy_priorities = order;
    test_product = policy;
    boot_env(3000, 1500);
    policy_priorities = NULL;
    g_cloud.auto_rtc_connect = false;
    g_media.preferred = video ? XIAOTAI_VIDEO_H264 : XIAOTAI_VIDEO_OFF;
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    assert(!xiaotai_live_set_contacts(&peer, 1));
    assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_BOUND, .generation = 1}));
    settle();
    assert(listening() && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);
}

static void deliver_idle_closed(void *ctx)
{
    const xiaotai_cloud_service_rtc_event ev = {
        .generation = *(const uint64_t *)ctx, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
    };
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
}

static void idle_fence(void *ctx)
{
    xiaotai_signal_give(ctx);
}

static void close_during_idle(uint64_t generation)
{
    /* The RTC task can publish CLOSED before IDLE leaves BUSINESS.
     * Let the owner process that event and any resulting listen job
     * while a concurrent IDLE still owns the slot. */
    static uint64_t closing;
    closing = generation;
    atomic_store(&g_cloud.ending, true);
    assert(!xiaotai_run(deliver_idle_closed, &closing));
    if (!xiaotai_on_owner()) {
        xiaotai_signal_t fence;
        assert(!xiaotai_signal_init(&fence));
        for (int i = 0; i < 2; ++i) {
            assert(!xiaotai_run(idle_fence, &fence));
            assert(xiaotai_signal_take(&fence, 2000U));
        }
        xiaotai_signal_deinit(&fence);
    }
    atomic_store(&g_cloud.ending, false);
}

static void test_standby_entry(const char *entry)
{
    static const xiaotai_product_policy_t immediate = {
        .call_policy = {.answer_mode = XIAOTAI_ANSWER_ALWAYS_AUTO, .busy_policy = XIAOTAI_BUSY_REJECT},
    };
    const bool observe = !strcmp(entry, "observe");
    const bool automatic = !strcmp(entry, "auto");
    const bool ai = !strcmp(entry, "ai");
    const bool room = !strcmp(entry, "room");
    boot_listener(observe ? &immediate : (automatic || ai || room) ? &doorbell : &companion,
                  ai || room ? doorbell_order : view_order, true);
    g_cloud.auto_rtc_connect = true;
    if (ai) {
        (void)ai313_start_active_ai();
    } else if (room) {
        view_post(XIAOTAI_UI_ROOM_JOIN, 0);
        join_ack();
        assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    } else if (!strcmp(entry, "dial")) {
        view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && !strcmp(g_cloud.last_dial_peer, "peer"));
    } else {
        if (observe) {
            assert(!xiaotai_run(observe_start, &s_settled) && xiaotai_signal_take(&s_settled, 2000));
            g_cloud.busy_once = true;
        }
        policy_ring("visitor", false);
        if (!automatic && !observe) {
            assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
            view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
        }
        if (observe) {
            assert(g_cloud.rtc_idle_calls == 2);
            assert(snap_now().call.end_reason != XIAOTAI_UI_HANDOVER_FAILED);
            assert(observe_returned);
        }
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    }
    assert(!listening());
    if (ai) {
        g_cloud.auto_rtc_connect = false;
        atomic_store(&g_cloud.close_during_idle, true);
        view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
        assert(!atomic_load(&g_cloud.close_during_idle));
        assert(!atomic_load(&g_cloud.end_clashes));
        assert(listening());
    }
}

static void test_view_priority(void)
{
    for (unsigned i = 0; i < (XIAOTAI_FEATURE_REMOTE_CONTROL ? 3U : 2U); ++i) {
        const bool video = i != 2;
        boot_listener(&companion, i == 0 ? doorbell_order : view_order, video);
        const uint64_t rtc = g_cloud.last_rtc_gen;
        live_lock_acquire();
        const uint64_t standby_key = g_live.fg_lease.key.id;
        live_lock_release();
        if (i == 1) view_post(XIAOTAI_UI_VIEW_OPEN, 0);
        view_connected(rtc);
        live_lock_acquire();
        assert(g_live.fg_lease.granted && g_live.fg_lease.key.id != standby_key);
        assert(video ? live_snap_locked()->view.state == XIAOTAI_UI_SESSION_ACTIVE
                     : g_live.view.role == VIEW_CONTROL_CONNECTED);
        live_lock_release();
        if (i == 0) {
            view_post(XIAOTAI_UI_AI_START, 0);
            view_post(XIAOTAI_UI_ROOM_JOIN, 0);
            assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
        } else {
            policy_ring("visitor", false);
            view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
            assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
        }
        assert(!g_cloud.rtc_idle_calls && g_cloud.last_rtc_gen == rtc);
        live_lock_acquire();
        assert(video ? live_snap_locked()->view.state == XIAOTAI_UI_SESSION_ACTIVE
                     : g_live.view.role == VIEW_CONTROL_CONNECTED);
        live_lock_release();
    }
}
