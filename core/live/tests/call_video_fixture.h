// SPDX-License-Identifier: MIT
#pragma once
/* Call direction replays using the live business harness. */
static xiaotai_cloud_service_call_signal device_video_answer(void)
{
    return (xiaotai_cloud_service_call_signal){
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED, .room_id = "out-room-1",
        .video = true, .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV,
        .peer_video = {XIAOTAI_CLOUD_SERVICE_CODEC_H264_THEN_MJPEG, XIAOTAI_CLOUD_SERVICE_CODEC_H264},
    };
}

static void test_contact_video_directions(void)
{
    boot_env(1000, 1000);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 1U << XIAOTAI_VIDEO_H264, .down_mask = 1U << XIAOTAI_VIDEO_MJPEG,
        .duplex_mask = 2, .screen_width = 320, .screen_height = 240};
    install_extensions(&g_cloud);
    const uint8_t send = XIAOTAI_CLOUD_SERVICE_CODEC_H264, recv = XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG;
    const struct {
        xiaotai_cloud_service_peer_video peer;
        uint8_t expected;
    } cases[] = {
        {{0, 0}, XIAOTAI_UI_CALL_VIDEO_NONE},
        {{255, 255}, XIAOTAI_UI_CALL_VIDEO_NONE},
        {{send, recv}, XIAOTAI_UI_CALL_VIDEO_NONE},
        {{0, send}, XIAOTAI_UI_CALL_VIDEO_SENDONLY},
        {{recv, 0}, XIAOTAI_UI_CALL_VIDEO_RECVONLY},
        {{recv, send}, XIAOTAI_UI_CALL_VIDEO_SENDRECV},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const xiaotai_cloud_service_contact rows[] = {
            {.id = "device", .peer_video = cases[i].peer},
            {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "w", .peer_video = cases[i].peer},
        };
        assert(!xiaotai_live_set_contacts(rows, 2));
        const xiaotai_ui_snapshot_t s = snap_now();
        xiaotai_ui_contact_t d;
        xiaotai_ui_wechat_contact_t w;
        assert(!xiaotai_ui_contact(s.contacts_generation, 0, &d));
        assert(!xiaotai_ui_wechat_contact(s.wechat_contacts_revision, 0, &w));
        assert(d.video_dir == cases[i].expected);
        assert(w.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] == cases[i].expected);
        if (!cases[i].expected) {
            xiaotai_ui_request_t req = make_req(XIAOTAI_UI_VIDEO_DIAL, s.contacts_generation);
            assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_NOT_SUPPORTED);
            req.action = XIAOTAI_UI_WECHAT_VIDEO_DIAL;
            assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_NOT_SUPPORTED);
            assert(!wx_calls && !g_cloud.last_dial_peer[0] && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
        }
    }
}

static void test_wechat_receive_only(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    /* Incoming WeChat recv-only video (up_mask=0, down_mask=MJPEG):
     * binds live_pump video_stream=1 (video || down), sends PULL_VIDEO, profile stays XIAOTAI_H264_LIVE. */
    memset(&g_live_asm, 0, sizeof g_live_asm);
    boot_with_pump(600, 600, &pump);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 0U,
        .down_mask = 1U << XIAOTAI_VIDEO_MJPEG,
        .duplex_mask = 0U,
        .screen_width = 800,
        .screen_height = 480,
    };
    install_extensions(&g_cloud);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0U, 58U, true);
    assert(snap_now().call.video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(snap_now().call.video && snap_now().call.video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY);
    assert(snap_now().call_video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY);
    assert(sub_video == 1U && g_cloud.rtc_cmd_calls == 1U);
    assert(g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO);
    assert(g_media.prepared == XIAOTAI_VIDEO_OFF && g_media.down == XIAOTAI_VIDEO_MJPEG);
    assert(g_media.last_profile == XIAOTAI_H264_LIVE);
    assert(g_live_asm.last_audio_stream == 0U && g_live_asm.last_video_stream == 1U);
    closed_event(g_cloud.last_rtc_gen);

    /* A receive-only contact cannot grant camera access, even when the
     * local camera exists and the answer advertises both directions. */
    boot_with_pump(600, 600, &pump);
    test_caps.up_mask = 1U << XIAOTAI_VIDEO_H264;
    test_caps.duplex_mask = 2;
    install_extensions(&g_cloud);
    const xiaotai_cloud_service_contact row = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "first",
        .peer_video.up_video = XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG};
    const xiaotai_cloud_service_contact_stats stats = {
        .has_first_wechat = true, .wechat = 1, .first_wechat.name = "First"};
    assert(!xiaotai_live_set_book(&row, 1, &stats));
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    assert(wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY);
    assert((call_resources & XIAOTAI_RESOURCE_SCREEN) && !(call_resources & XIAOTAI_RESOURCE_CAMERA));
    assert(snap_now().call.video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 59U, true);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && snap_now().call.video);
    assert(snap_now().call_video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY);
    assert(g_media.prepared == XIAOTAI_VIDEO_OFF && g_media.down == XIAOTAI_VIDEO_MJPEG && sub_video == 1);
    assert(!(snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE)));
    closed_event(g_cloud.last_rtc_gen);

    /* Missing/unknown room types are delivered as audio by the cloud adapter. */
    boot_with_pump(600, 600, &pump);
    install_extensions(&g_cloud);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 80);
    assert(!snap_now().call.video && snap_now().call.video_dir == XIAOTAI_UI_CALL_VIDEO_NONE);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && !g_media.prepared && !g_media.down && !sub_video);
    closed_event(g_cloud.last_rtc_gen);

    for (unsigned i = 0; i < 2; ++i) {
        boot_with_pump(600, 600, &pump);
        install_extensions(&g_cloud);
        xiaotai_cloud_service_voip_signal sig = {
            .online_gen = 1, .kind = XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, .ref = {{1, 81 + i}},
            .video = true, .video_dir = i ? 255 : 0, .peer_video = matching_peer()};
        assert(!xiaotai_run(wx_job, &sig));
        settle();
        assert(snap_now().call.video && snap_now().call.video_dir == XIAOTAI_UI_CALL_VIDEO_NONE);
        view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && !g_media.prepare_calls);
    }
}
