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

/* Independent exhaustive oracle: compare the published rectangle with
 * every legal subset, including the cases with only one usable direction. */
static void test_three_codec_projection(void)
{
    const uint8_t all = XIAOTAI_CLOUD_SERVICE_VIDEO_BITS_ALL;
    const unsigned count[] = {0, 1, 1, 2, 1, 2, 2, 3};
    const unsigned priority[] = {0, 2, 1, 3, 4, 6, 5, 7};
    uint16_t pairs[8][8] = {0};
    for (unsigned u = 0; u <= all; ++u)
        for (unsigned d = 0; d <= all; ++d)
            for (unsigned i = 0; i < 3; ++i)
                for (unsigned j = 0; j < 3; ++j)
                    if ((u & (1U << i)) && (d & (1U << j)))
                        pairs[u][d] |= xiaotai_video_duplex_bit(i + 1, j + 1);
    xiaotai_media_video_capabilities_t caps = {
        .up_mask = all << 1, .down_mask = all << 1, .screen_width = 320, .screen_height = 240};
    for (unsigned mask = 0; mask < 512; ++mask) {
        caps.duplex_mask = mask;
        xiaotai_cloud_service_profile_fields profile = {0};
        live_profile_scenes(&profile, caps);
        const unsigned up = xiaotai_cloud_service_video_bits(profile.call.up_video);
        const unsigned down = xiaotai_cloud_service_video_bits(profile.call.down_video);
        ASSERT_HOST(!(pairs[up][down] & ~mask));
        ASSERT_HOST(!!(up && down) == !!mask);
        ASSERT_HOST(profile.voip.up_video <= XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG &&
                   profile.voip.down_video <= XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG);
        for (unsigned u = 0; u <= all; ++u) {
            for (unsigned d = 0; d <= all; ++d) {
                if ((pairs[u][d] & ~mask) || (mask && (!u || !d))) continue;
                ASSERT_HOST(count[up] + count[down] >= count[u] + count[d]);
                if (count[up] + count[down] != count[u] + count[d]) continue;
                ASSERT_HOST(priority[up] > priority[u] || (up == u && priority[down] >= priority[d]));
            }
        }
    }
    caps.up_mask = caps.down_mask = 1U << XIAOTAI_VIDEO_H265;
    xiaotai_cloud_service_profile_fields profile = {0};
    live_profile_scenes(&profile, caps);
    ASSERT_HOST(profile.call.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_H265 &&
               profile.call.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_H265);
    ASSERT_HOST(profile.voip.up_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE &&
               profile.voip.down_video == XIAOTAI_CLOUD_SERVICE_CODEC_NONE);
}

static void test_call_profile_projection(void)
{
    const uint8_t h = XIAOTAI_CLOUD_SERVICE_CODEC_H264, m = XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG;
    const uint8_t both = XIAOTAI_CLOUD_SERVICE_VIDEO_SET(3U), none = XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
    /* Indexed by the four concurrent pairs HH, HM, MH and MM, least significant first. */
    const xiaotai_cloud_service_peer_video expected[] = {
        {both, none}, {h, h}, {h, m}, {h, both},
        {m, h}, {both, h}, {h, m}, {both, h},
        {m, m}, {h, h}, {both, m}, {both, m},
        {m, both}, {both, h}, {both, m}, {both, both},
    };
    const uint8_t codecs = (1U << XIAOTAI_VIDEO_H264) | (1U << XIAOTAI_VIDEO_MJPEG);
    xiaotai_media_video_capabilities_t caps = {
        .up_mask = codecs, .down_mask = codecs, .screen_width = 320, .screen_height = 240};
    for (unsigned mask = 0; mask < sizeof expected / sizeof *expected; ++mask) {
        caps.duplex_mask = mask;
        xiaotai_cloud_service_profile_fields profile = {0};
        live_profile_scenes(&profile, caps);
        ASSERT_HOST(profile.call.up_video == expected[mask].up_video);
        ASSERT_HOST(profile.call.down_video == expected[mask].down_video);
        ASSERT_HOST(profile.call_layout.has_video_layout && profile.call_layout.has_down_video_rotation == !!mask);
        ASSERT_HOST(profile.voip.up_video <= m && profile.voip.down_video <= m);
    }
}

static void test_device_codec_intersection(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    const uint8_t h = XIAOTAI_VIDEO_H264, m = XIAOTAI_VIDEO_MJPEG;
    const uint8_t hevc = XIAOTAI_VIDEO_H265, jpeg = 1U << m;
    const uint8_t both = (1U << h) | jpeg, all = both | (1U << hevc);
    const uint8_t three = XIAOTAI_CLOUD_SERVICE_VIDEO_SET(XIAOTAI_CLOUD_SERVICE_VIDEO_BITS_ALL);
    const uint8_t avc = XIAOTAI_CLOUD_SERVICE_CODEC_H264;
    const uint8_t hm = XIAOTAI_CLOUD_SERVICE_CODEC_H264_THEN_MJPEG;
    const uint8_t mh = XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG_THEN_H264;
    const uint8_t mj = XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG, none = XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
    const struct {
        uint8_t down_mask;
        uint16_t duplex;
        xiaotai_cloud_service_peer_video peer;
        uint8_t up, down;
    } cases[] = {
        {all, 0x1ff, {three, three}, hevc, hevc}, /* concurrency withdrawn before answer */
        {all, 0x1ff, {three, three}, hevc, hevc},
        {all, 0x1ff, {avc, avc}, h, h},
        {all, 0x1ff, {mj, mj}, m, m},
        {all, 0x1ff, {three, none}, 0, hevc},
        {all, 0x1ff, {none, three}, hevc, 0},
        {all, 0x01, {three, three}, h, h},
        {all, xiaotai_video_duplex_bit(hevc, h) | xiaotai_video_duplex_bit(h, hevc), {three, three}, hevc, h},
        {both, 0x0f, {mh, hm}, h, h},
        {both, 0x0f, {hm, mh}, h, h},
        {jpeg, 0x0a, {hm, mj}, m, m},
        {both, 0x08, {hm, mh}, m, m},
        {0, 0, {hm, mj}, m, 0},
        {jpeg, 0x0a, {hm, none}, 0, m},
        {both, 0, {none, mj}, m, 0},
        {both, 0, {hm, none}, 0, 0},
        {both, 0x0f, {none, none}, 0, 0},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        boot_with_pump(1000, 1000, &pump);
        test_caps = (xiaotai_media_video_capabilities_t){
            .up_mask = all, .down_mask = cases[i].down_mask, .duplex_mask = cases[i].duplex,
            .screen_width = 320, .screen_height = 240};
        install_extensions(&g_cloud);
        const xiaotai_cloud_service_call_signal sig = {
            .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
            .room_id = "codec", .caller_id = "peer", .video = true,
            .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV, .peer_video = cases[i].peer};
        ASSERT_HOST(!xiaotai_live_feed_call_signal(&sig));
        settle();
        if (!cases[i].up && !cases[i].down) {
            ASSERT_HOST(call_idle() && g_cloud.call_reject_calls == 1 && !g_media.prepare_calls);
            continue;
        }
        ASSERT_HOST(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
        if (i == 0) {
            /* Both paths remain available, but this pair lost concurrency during ringing. */
            test_caps.duplex_mask = xiaotai_video_duplex_bit(h, h);
            live_set_video_caps(test_caps);
            view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
            ASSERT_HOST(call_idle() && !g_media.prepare_calls && g_cloud.call_reject_calls == 1);
            continue;
        }
        view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
        ASSERT_HOST(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        ASSERT_HOST(g_media.prepared == cases[i].up && g_media.down == cases[i].down);
        ASSERT_HOST(!!(call_resources & XIAOTAI_RESOURCE_CAMERA) == !!cases[i].up);
        ASSERT_HOST(!!(call_resources & XIAOTAI_RESOURCE_SCREEN) == !!cases[i].down);
        closed_event(g_cloud.last_rtc_gen);
    }

    /* A final answer may change both codecs within the granted directions. */
    boot_with_pump(1000, 1000, &pump);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = all, .down_mask = all, .duplex_mask = 0x1ff, .screen_width = 320, .screen_height = 240};
    install_extensions(&g_cloud);
    const xiaotai_cloud_service_contact cached = {.id = "device", .peer_video = {three, three}};
    ASSERT_HOST(!xiaotai_live_set_contacts(&cached, 1));
    view_post(XIAOTAI_UI_VIDEO_DIAL, snap_now().contacts_generation);
    ASSERT_HOST((call_resources & XIAOTAI_RESOURCE_CAMERA) && (call_resources & XIAOTAI_RESOURCE_SCREEN));
    xiaotai_cloud_service_call_signal narrowed = device_video_answer();
    narrowed.peer_video = (xiaotai_cloud_service_peer_video){avc, mj};
    ASSERT_HOST(!xiaotai_live_feed_call_signal(&narrowed));
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    ASSERT_HOST(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_media.prepared == m && g_media.down == h);
    closed_event(g_cloud.last_rtc_gen);

    /* Refresh the cached H.264 offer on answer, without acquiring a new direction. */
    boot_with_pump(1000, 1000, &pump);
    test_caps = (xiaotai_media_video_capabilities_t){.up_mask = all};
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_VIDEO_DIAL, snap_now().contacts_generation);
    ASSERT_HOST((call_resources & XIAOTAI_RESOURCE_CAMERA) && !(call_resources & XIAOTAI_RESOURCE_SCREEN));
    xiaotai_cloud_service_call_signal answer = device_video_answer();
    answer.peer_video.down_video = mj;
    ASSERT_HOST(!xiaotai_live_feed_call_signal(&answer));
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    ASSERT_HOST(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_media.prepared == m && !g_media.down);
    closed_event(g_cloud.last_rtc_gen);

    const xiaotai_cloud_service_contact rows[] = {
        {.id = "device", .peer_video.down_video = mj},
        {.id = "first", .source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .peer_video.down_video = mj},
    };
    ASSERT_HOST(!xiaotai_live_set_contacts(rows, 2));
    const xiaotai_ui_snapshot_t snap = snap_now();
    xiaotai_ui_contact_t device;
    xiaotai_ui_wechat_contact_t wechat;
    ASSERT_HOST(!xiaotai_ui_contact(snap.contacts_generation, 0, &device));
    ASSERT_HOST(!xiaotai_ui_wechat_contact(snap.wechat_contacts_revision, 0, &wechat));
    ASSERT_HOST(device.video_dir == XIAOTAI_UI_CALL_VIDEO_SENDONLY);
    ASSERT_HOST(wechat.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] == XIAOTAI_UI_CALL_VIDEO_NONE);
}

static uint64_t check_bridge_contact(const xiaotai_cloud_service_wechat_entry *route, uint8_t expected)
{
    ASSERT_HOST(!xiaotai_live_set_wechat_entries(route, 1));
    const uint64_t revision = snap_now().wechat_contacts_revision;
    xiaotai_ui_wechat_contact_t peer;
    ASSERT_HOST(!xiaotai_ui_wechat_contact(revision, 0, &peer));
    ASSERT_HOST(peer.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] == expected);
    return revision;
}

static void test_wechat_bridge_dial(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    const uint8_t m = XIAOTAI_VIDEO_MJPEG, h = XIAOTAI_VIDEO_H264;
    const struct {
        uint8_t up, down, direction, request;
        bool voice_command;
    } cases[] = {
        {m, 0, XIAOTAI_UI_CALL_VIDEO_SENDONLY, XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY, false},
        {0, m, XIAOTAI_UI_CALL_VIDEO_RECVONLY, XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY, false},
        {h, m, XIAOTAI_UI_CALL_VIDEO_SENDRECV, XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV, false},
        {0, 0, XIAOTAI_UI_CALL_VIDEO_NONE, XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO, false},
        {m, 0, XIAOTAI_UI_CALL_VIDEO_SENDONLY, XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY, true},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        boot_with_pump(1000, 1000, &pump);
        test_caps = (xiaotai_media_video_capabilities_t){
            .up_mask = cases[i].up ? 1U << cases[i].up : 0, .down_mask = cases[i].down ? 1U << m : 0,
            .duplex_mask = 2, .screen_width = 320, .screen_height = 240};
        install_extensions(&g_cloud);
        xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
        ops.voip_call_by_ref = v3_voip_call_by_ref;
        ops.voip_access = wx_access;
        ops.voip_cancel = wx_cancel;
        ops.rtc_subscribe_video = video_sub;
        xiaotai_live_set_cloud((void *)&g_cloud, &ops);
        s_v3_voip_by_ref_calls = 0;
        xiaotai_cloud_service_wechat_entry route = {.ref = {{1, 71}}, .name = "妈妈", .video_capable = true};
        const uint64_t empty = check_bridge_contact(&route, XIAOTAI_UI_CALL_VIDEO_NONE);

        /* Either bridge direction alone must invalidate the cached contact view. */
        route.bridge_up = cases[i].up == h ? XIAOTAI_CLOUD_SERVICE_CODEC_H264 : XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG;
        const uint8_t up = cases[i].up ? XIAOTAI_UI_CALL_VIDEO_SENDONLY : XIAOTAI_UI_CALL_VIDEO_NONE;
        const uint64_t uplink = check_bridge_contact(&route, up);
        ASSERT_HOST(uplink != empty);
        route.bridge_down = XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG;
        ASSERT_HOST(check_bridge_contact(&route, cases[i].direction) != uplink);
        /* A bridge must not grant video when disabled or supplement an explicit offer. */
        route.video_capable = false;
        check_bridge_contact(&route, XIAOTAI_UI_CALL_VIDEO_NONE);
        route.video_capable = true;
        route.peer_video.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
        check_bridge_contact(&route, XIAOTAI_UI_CALL_VIDEO_NONE);
        route.peer_video.down_video = 0;
        check_bridge_contact(&route, cases[i].direction);
        xiaotai_ui_request_t req = make_req(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
        if (!cases[i].direction) {
            ASSERT_HOST(xiaotai_ui_post(&req) == XIAOTAI_ERR_NOT_SUPPORTED);
            ASSERT_HOST(!s_v3_voip_by_ref_calls && call_idle() && xiaotai_lease_idle());
            continue;
        }
        if (cases[i].voice_command) {
            g_cloud.auto_ai_handshake = true;
            feed_ai(ai313_start_active_ai(),
                    "{\"jsonrpc\":\"2.0\",\"id\":\"bridge\",\"method\":\"device_action\","
                    "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"妈妈\","
                    "\"call_type\":\"video\"}}}");
        } else {
            ASSERT_HOST(!view_enqueue(&req, xiaotai_ui_post));
        }
        settle();
        ASSERT_HOST(s_v3_voip_by_ref_calls == 1 && s_v3_last_wx_dir == cases[i].request);
        ASSERT_HOST(!!(call_resources & XIAOTAI_RESOURCE_CAMERA) == !!cases[i].up);
        ASSERT_HOST(!!(call_resources & XIAOTAI_RESOURCE_SCREEN) == !!cases[i].down);
        valid_invite = 101 + i;
        xiaotai_cloud_service_voip_signal sig = {
            .online_gen = 1, .attempt = wx_attempt, .ref = {{1, valid_invite}},
            .kind = XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, .video = true, .video_dir = cases[i].request,
            .bridge_up = route.bridge_up, .bridge_down = route.bridge_down};
        ASSERT_HOST(!xiaotai_run(wx_job, &sig));
        settle();
        ASSERT_HOST(g_cloud.last_rtc_gen && !call_idle());
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        const xiaotai_ui_snapshot_t active = snap_now();
        ASSERT_HOST(active.call.state == XIAOTAI_UI_CALL_TALKING && active.call.video);
        ASSERT_HOST(active.call_video_dir == cases[i].direction && active.call.video_dir == cases[i].direction);
        ASSERT_HOST(g_media.prepared == cases[i].up && g_media.down == cases[i].down);
        ASSERT_HOST(sub_video == !!cases[i].down);
        ASSERT_HOST(g_live_asm.last_audio_stream == 0 && g_live_asm.last_video_stream == 1);
        if (cases[i].up && !cases[i].down) {
            check_camera_gate();
            ASSERT_HOST(!snap_now().call_camera_off && snap_now().call_video_dir == cases[i].direction);
        }
        closed_event(g_cloud.last_rtc_gen);
    }
}

static void test_contact_video_directions(void)
{
    test_wechat_bridge_dial();
    test_device_codec_intersection();
    test_call_profile_projection();
    test_three_codec_projection();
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

static void device_offer_owner(void *ctx)
{
    assert(!xiaotai_live_feed_call_signal(ctx));
}

/* The cloud delivers on the owner even on builds with video calls pruned. */
static void test_video_during_voice_ring(void)
{
    boot_env(3000, 1000);
    test_caps = (xiaotai_media_video_capabilities_t){0};
    install_extensions(&g_cloud);
    const uint64_t first = ring_from("primary");
    const uint64_t ringing = tone;
    xiaotai_cloud_service_call_signal other = {
        .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "other", .caller_id = "peer",
        .video = true, .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY,
        .peer_video.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_H264};
#if !XIAOTAI_FEATURE_VIDEO_CALL
    assert(!xiaotai_on_owner());
    assert(xiaotai_live_feed_call_signal(&other) == XIAOTAI_ERR_NOT_SUPPORTED);
#endif
    assert(!xiaotai_run(device_offer_owner, &other));
    settle();
    assert(g_cloud.call_reject_calls == 1 && !strcmp(g_cloud.last_rejected_room, "other"));
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 93, true);
    assert(wx_reject_count == 1 && wx_reject_reason == XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED);
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call.generation == first && s.call.state == XIAOTAI_UI_CALL_RINGING && !s.call.video);
    assert(!s.call.busy_rejects && ringing && tone == ringing && xiaotai_lease_idle());
    view_post(XIAOTAI_UI_REJECT, first);
    assert(call_idle() && !tone);

    /* Empty device identifiers cannot identify the primary WeChat invitation. */
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 94);
    const uint64_t primary = snap_now().call.generation;
    xiaotai_live_diagnostics_t before, after;
    xiaotai_live_get_diagnostics(&before);
    other.room_id[0] = other.caller_id[0] = 0;
    assert(!xiaotai_run(device_offer_owner, &other));
    settle();
    xiaotai_live_get_diagnostics(&after);
    assert(after.duplicate_rings_ignored == before.duplicate_rings_ignored);
    assert(snap_now().call.generation == primary && snap_now().call_is_wechat);
    view_post(XIAOTAI_UI_REJECT, primary);
    assert(call_idle() && !tone);
}

static void test_wechat_incoming_video(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    const uint8_t h264 = XIAOTAI_CLOUD_SERVICE_CODEC_H264, jpeg = XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG;
    const uint8_t send = XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY, both = XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV;
    const struct {
        uint8_t dir, bridge_up, bridge_down;
        xiaotai_cloud_service_peer_video peer;
        bool camera, screen;
        uint8_t expected;
    } cases[] = {
        {send, h264, XIAOTAI_CLOUD_SERVICE_CODEC_NONE, {0, 0}, true, false, XIAOTAI_UI_CALL_VIDEO_SENDONLY},
        {both, 0, 0, {jpeg, h264}, true, false, XIAOTAI_UI_CALL_VIDEO_SENDONLY},
        {send, 0, 0, {0, h264}, true, false, XIAOTAI_UI_CALL_VIDEO_SENDONLY},
        {both, h264, jpeg, {0, 0}, true, true, XIAOTAI_UI_CALL_VIDEO_SENDRECV},
        {both, 0, 0, {jpeg, h264}, true, true, XIAOTAI_UI_CALL_VIDEO_SENDRECV},
        {send, h264, 0, {0, 0}, false, false, XIAOTAI_UI_CALL_VIDEO_NONE},
        {send, 0, 0, {0, jpeg}, true, false, XIAOTAI_UI_CALL_VIDEO_NONE},
        {send, jpeg, 0, {0, 0}, true, false, XIAOTAI_UI_CALL_VIDEO_NONE},
        {send, h264, 0, {jpeg, 0}, true, false, XIAOTAI_UI_CALL_VIDEO_NONE},
        {XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY, h264, 0, {0, 0}, true, false, XIAOTAI_UI_CALL_VIDEO_NONE},
        {0, h264, 0, {0, 0}, true, false, XIAOTAI_UI_CALL_VIDEO_NONE},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        boot_with_pump(1000, 1000, &pump);
        test_caps = (xiaotai_media_video_capabilities_t){
            .up_mask = cases[i].camera ? 1U << XIAOTAI_VIDEO_H264 : 0,
            .down_mask = cases[i].screen ? 1U << XIAOTAI_VIDEO_MJPEG : 0,
            .screen_width = 320, .screen_height = 240, .duplex_mask = 2};
        install_extensions(&g_cloud);
        valid_invite = 90 + i;
        xiaotai_cloud_service_voip_signal sig = {
            .online_gen = 1, .kind = XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, .ref = {{1, valid_invite}},
            .video = true, .video_dir = cases[i].dir, .peer_video = cases[i].peer,
            .bridge_up = cases[i].bridge_up, .bridge_down = cases[i].bridge_down};
        const uint64_t before = last_tone;
        assert(!xiaotai_run(wx_job, &sig));
        settle();
        const xiaotai_ui_snapshot_t ring = snap_now();
        if (!cases[i].expected) {
            assert(ring.call.state == XIAOTAI_UI_CALL_IDLE && !ring.call.ringing && last_tone == before);
            assert(!(ring.actions & (UINT64_C(1) << XIAOTAI_UI_ANSWER)) && xiaotai_lease_idle());
            assert(wx_reject_count == 1 && wx_reject_reason == XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED);
            assert(!valid_invite && !g_media.prepare_calls && !g_cloud.rtc_start_calls);
            continue;
        }
        assert(ring.call.state == XIAOTAI_UI_CALL_RINGING && ring.call.video);
        assert(ring.call.video_dir == cases[i].expected);
        view_post(XIAOTAI_UI_ANSWER, ring.call.generation);
        assert(!wx_reject_count && g_cloud.last_rtc_gen);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && snap_now().call.video_dir == cases[i].expected);
        assert(g_media.prepared == XIAOTAI_VIDEO_H264 && g_media.last_profile == XIAOTAI_H264_VOIP);
        assert(g_media.down == (cases[i].screen ? XIAOTAI_VIDEO_MJPEG : XIAOTAI_VIDEO_OFF));
        assert(sub_video == cases[i].screen && g_cloud.rtc_cmd_calls == cases[i].screen);
        closed_event(g_cloud.last_rtc_gen);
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
        assert(call_idle() && wx_reject_count == 1 && !g_media.prepare_calls);
        assert(!(snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_ANSWER)));
    }
}
