// SPDX-License-Identifier: MIT
#pragma once

/* ------------------------------------------- v3 contract actions & subviews */

static unsigned s_v3_room_create_calls;
static char s_v3_last_room_create_pw[8];
static unsigned s_v3_room_join_calls;
static char s_v3_last_room_join_pw[8];
static unsigned s_v3_room_leave_calls;
static unsigned s_v3_bind_replay_calls;
static unsigned s_v3_setting_cb_calls;
static xiaotai_ui_setting_key_t s_v3_last_setting_key;
static uint16_t s_v3_last_setting_val;
static unsigned s_v3_set_capture_calls;
static bool s_v3_last_capture_tx, s_v3_capture_error, s_v3_closing_ptt, s_v3_hanging_up;

static xiaotai_err_t v3_room_create(xiaotai_cloud_service_session *cs, const char *password)
{
    (void)cs;
    ++s_v3_room_create_calls;
    snprintf(s_v3_last_room_create_pw, sizeof s_v3_last_room_create_pw, "%s", password ? password : "");
    g_cloud.assigned_room.assigned = true;
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "rm-v3-%u", s_v3_room_create_calls);
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "778899");
    ++g_cloud.assigned_room.version;
    return XIAOTAI_OK;
}

static xiaotai_err_t v3_room_join(xiaotai_cloud_service_session *cs, const char *code, const char *password)
{
    (void)cs;
    ++s_v3_room_join_calls;
    snprintf(s_v3_last_room_join_pw, sizeof s_v3_last_room_join_pw, "%s", password ? password : "");
    g_cloud.assigned_room.assigned = true;
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "rm-join-%u", s_v3_room_join_calls);
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "%s", code ? code : "");
    ++g_cloud.assigned_room.version;
    return XIAOTAI_OK;
}

static xiaotai_err_t v3_room_leave(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_room *room)
{
    (void)cs;
    (void)room;
    ++s_v3_room_leave_calls;
    g_cloud.assigned_room.assigned = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t v3_bind_action(uint8_t action, uint64_t generation, bool from_external, void *ctx)
{
    (void)ctx;
    (void)generation;
    if (from_external) return XIAOTAI_ERR_NOT_ALLOWED;
    if (action == XIAOTAI_UI_BIND_REPLAY_CODE) ++s_v3_bind_replay_calls;
    return XIAOTAI_OK;
}

static xiaotai_err_t v3_on_setting(xiaotai_ui_setting_key_t key, uint16_t val, void *ctx)
{
    (void)ctx;
    ++s_v3_setting_cb_calls;
    s_v3_last_setting_key = key;
    s_v3_last_setting_val = val;
    return XIAOTAI_OK;
}

static xiaotai_media_status_t v3_set_capture(uint64_t gen, bool transmit)
{
    (void)gen;
    if (s_v3_closing_ptt && !transmit) assert(snap_now().ptt);
    if (s_v3_hanging_up) assert(!transmit && snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    ++s_v3_set_capture_calls;
    s_v3_last_capture_tx = transmit;
    return s_v3_capture_error ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK;
}

#define TICK_CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

static void check_countdown(uint32_t seconds, uint64_t revision)
{
    for (unsigned i = 0; i < 8; ++i) {
        xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
        TICK_CHECK(!xiaotai_ui_snapshot(&s));
        TICK_CHECK(s.bind_expiry_known && s.bind_remaining_s == seconds);
        TICK_CHECK(s.revision == revision);
    }
}

static void test_v3_contract_actions_and_subviews(void)
{
    s_v3_voip_by_ref_calls = 0;
    s_v3_room_create_calls = 0;
    s_v3_room_join_calls = 0;
    s_v3_room_leave_calls = 0;
    s_v3_bind_replay_calls = 0;
    s_v3_contacts_refresh_calls = 0;
    s_v3_setting_cb_calls = 0;
    s_v3_set_capture_calls = 0;

    boot_env(500, 500);
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.voip_call = wx_call;
    ops.voip_call_by_ref = v3_voip_call_by_ref;
    ops.voip_access = wx_access;
    ops.voip_cancel = wx_cancel;
    ops.voip_reject = xiaotai_live_cloud_ops_production().voip_reject;
    ops.rtc_subscribe_video = video_sub;
    ops.room_create = v3_room_create;
    ops.room_join = v3_room_join;
    ops.room_leave = v3_room_leave;
    ops.room_member_read = read_member;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(void *)&g_cloud, &ops);

    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.get_video_capabilities = query_caps;
    test_caps = (xiaotai_media_video_capabilities_t){.up_mask = 2};
    media.set_capture = v3_set_capture;
    xiaotai_live_set_media(&media);
    g_media.preferred = XIAOTAI_VIDEO_H264;

    const xiaotai_live_bind_hooks_t bhooks = {.on_action = v3_bind_action};
    xiaotai_live_set_bind_hooks(&bhooks);
    const xiaotai_live_system_hooks_t shocks = {
        .contacts_refresh = v3_contacts_refresh,
        .on_setting_changed = v3_on_setting,
    };
    xiaotai_live_set_system_hooks(&shocks);

    xiaotai_ui_request_t talk = make_req(XIAOTAI_UI_AI_START, 0);
    TICK_CHECK(!xiaotai_ui_post(&talk));
    settle();
    const xiaotai_ui_snapshot_t ai = snap_now();
    TICK_CHECK(ai.ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    xiaotai_os_host_advance_us(1000000);
    TICK_CHECK(snap_now().ai.elapsed_s == ai.ai.elapsed_s + 1 && snap_now().revision == ai.revision + 1);
    talk = make_req(XIAOTAI_UI_AI_STOP, ai.ai.generation);
    TICK_CHECK(!xiaotai_ui_post(&talk));
    settle();

    /* 1. Multi-WeChat opaque entries & subview revision gating (0 wx_* leak). */
    const xiaotai_cloud_service_wechat_entry wx_entries[2] = {
        {.ref = {{11U, 101U}}, .video_capable = true, .name = "Mom"},
        {.ref = {{11U, 202U}}, .video_capable = false, .name = "Dad", .peer_video = matching_peer()},
    };
    assert(xiaotai_live_set_wechat_entries(wx_entries, 2U) == XIAOTAI_OK);
    xiaotai_ui_snapshot_t snap = snap_now();
    assert(snap.wechat_count == 2U && snap.wechat_contacts_revision > 0U);
    xiaotai_ui_wechat_contact_t wc = {.video_capable = 99U, .name = "untouched"};
    assert(xiaotai_ui_wechat_contact(0U, 0U, &wc) == XIAOTAI_ERR_INVALID_ARG && !strcmp(wc.name, "untouched"));
    assert(xiaotai_ui_wechat_contact(snap.wechat_contacts_revision + 1U, 0U, &wc) == XIAOTAI_ERR_INVALID_STATE &&
           !strcmp(wc.name, "untouched"));
    assert(xiaotai_ui_wechat_contact(snap.wechat_contacts_revision, 2U, &wc) == XIAOTAI_ERR_NOT_FOUND &&
           !strcmp(wc.name, "untouched"));
    assert(xiaotai_ui_wechat_contact(snap.wechat_contacts_revision, 1U, &wc) == XIAOTAI_OK);
    assert(!strcmp(wc.name, "Dad") && wc.video_capable == 0U);

    /* 2. Multi-WeChat dial with value=1 routes via voip_call_by_ref with opaque ref {11, 202}. */
    xiaotai_ui_request_t req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof req,
        .action = XIAOTAI_UI_WECHAT_VIDEO_DIAL,
        .value = 1U,
        .generation = snap.contacts_generation,
    };
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    settle();
    assert(s_v3_voip_by_ref_calls == 1U && s_v3_last_wx_ref.opaque[0] == 11U && s_v3_last_wx_ref.opaque[1] == 202U);
    snap = snap_now();
    assert(snap.call.state == XIAOTAI_UI_CALL_DIALING && snap.call_is_wechat == 1U && !strcmp(snap.call.peer, "Dad"));

    /* Complete WeChat call to TALKING and verify CALL_MIC_TOGGLE / CALL_CAMERA_TOGGLE / CALL_VIDEO_ROTATE. */
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 41U, true);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    snap = snap_now();
    assert(snap.call.state == XIAOTAI_UI_CALL_TALKING && snap.call_mic_muted == 0U && snap.call_camera_off == 0U);
    xiaotai_os_host_advance_us(1000000);
    TICK_CHECK(snap_now().call.talking_s == snap.call.talking_s + 1 && snap_now().revision == snap.revision + 1);
    const uint64_t call_gen = snap.call.generation;

    view_post(XIAOTAI_UI_CALL_MIC_TOGGLE, call_gen);
    assert(snap_now().call_mic_muted == 1U && s_v3_set_capture_calls >= 1U && !s_v3_last_capture_tx);
    view_post(XIAOTAI_UI_CALL_MIC_TOGGLE, call_gen);
    assert(snap_now().call_mic_muted == 0U && s_v3_last_capture_tx);

    if (snap_now().call.video) {
        assert(!(snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE)));
        view_post(XIAOTAI_UI_CALL_VIDEO_ROTATE, call_gen);
        assert(snap_now().call_video_rotation == 1U);
        view_post(XIAOTAI_UI_CALL_VIDEO_ROTATE, call_gen);
        assert(snap_now().call_video_rotation == 2U);
    }

    /* Hang up and verify recent_calls subview recorded the call with revision bump. */
    const unsigned before_hangup = s_v3_set_capture_calls;
    s_v3_hanging_up = true;
    view_post(XIAOTAI_UI_HANGUP, call_gen);
    s_v3_hanging_up = false;
    assert(s_v3_set_capture_calls == before_hangup + 1 && !s_v3_last_capture_tx);
    snap = snap_now();
    assert(snap.call.state == XIAOTAI_UI_CALL_IDLE && snap.recent_calls_count == 1U && snap.recent_calls_revision > 0U);
    xiaotai_ui_recent_call_t rc = {.peer = "untouched"};
    assert(xiaotai_ui_recent_call(snap.recent_calls_revision + 1U, 0U, &rc) == XIAOTAI_ERR_INVALID_STATE &&
           !strcmp(rc.peer, "untouched"));
    assert(xiaotai_ui_recent_call(snap.recent_calls_revision, 0U, &rc) == XIAOTAI_OK);
    assert(rc.is_wechat == 1U && rc.direction == XIAOTAI_UI_CALL_DIR_OUTGOING &&
           rc.contact_index_valid == 1U && rc.contact_index == 1U && !strcmp(rc.peer, "Dad"));

    /* A failed close leaves the transport held. Retire this call rather
     * than showing an open mic with no way to release the pending ticket. */
    assert(!xiaotai_ui_post(&req));
    settle();
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 42U, true);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    s_v3_capture_error = true;
    view_post(XIAOTAI_UI_CALL_MIC_TOGGLE, snap_now().call.generation);
    s_v3_capture_error = false;
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(snap_now().call.end_reason == XIAOTAI_UI_HANDOVER_FAILED);

    /* 3. ROOM_CREATE_OPEN, ROOM_DISCONNECT (preserves assignment), ROOM_CREATE_PROTECTED, ROOM_JOIN_INVITE (empty pw). */
    view_post(XIAOTAI_UI_ROOM_CREATE_OPEN, 0U);
    snap = snap_now();
    assert(s_v3_room_create_calls == 1U && s_v3_last_room_create_pw[0] == '\0');
    assert(snap.room.state == XIAOTAI_UI_SESSION_CONNECTING && snap.room_created_locally == 1U &&
           snap.room_has_password == 0U && !strcmp(snap.room_code, "778899"));
    join_ack();
    snap = snap_now();
    assert(snap.room.state == XIAOTAI_UI_SESSION_ACTIVE);
    xiaotai_os_host_advance_us(1000000);
    TICK_CHECK(snap_now().room.elapsed_s == snap.room.elapsed_s + 1 && snap_now().revision == snap.revision + 1);
    xiaotai_ui_room_password_t pw = {0};
    assert(xiaotai_ui_room_password_local(snap.room.generation, &pw) == XIAOTAI_ERR_NOT_FOUND);

    const unsigned leave_before = s_v3_room_leave_calls;
    view_post(XIAOTAI_UI_ROOM_TALK, snap.room.generation);
    assert(snap_now().ptt);
    s_v3_closing_ptt = true;
    view_post(XIAOTAI_UI_ROOM_LISTEN, snap.room.generation);
    assert(!snap_now().ptt);
    view_post(XIAOTAI_UI_ROOM_TALK, snap.room.generation);
    assert(snap_now().ptt);
    view_post(XIAOTAI_UI_ROOM_DISCONNECT, snap.room.generation);
    s_v3_closing_ptt = false;
    snap = snap_now();
    assert(snap.room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s_v3_room_leave_calls == leave_before); /* disconnect MUST NOT call room_leave */
    assert(!strcmp(snap.room_code, "778899"));     /* assignment preserved */

    view_post(XIAOTAI_UI_ROOM_CREATE_PROTECTED, 0U);
    snap = snap_now();
    assert(s_v3_room_create_calls == 2U && strlen(s_v3_last_room_create_pw) == 4U);
    assert(snap.room.state == XIAOTAI_UI_SESSION_CONNECTING && snap.room_created_locally == 1U &&
           snap.room_has_password == 1U);
    join_ack();
    snap = snap_now();
    assert(snap.room.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(xiaotai_ui_room_password_local(snap.room.generation, &pw) == XIAOTAI_OK &&
           !strcmp(pw.digits, s_v3_last_room_create_pw));
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap.room.generation);
    assert(s_v3_room_leave_calls == leave_before + 1U && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);

    /* Open-room invite with empty password succeeds; malformed 2-digit password rejected. */
    xiaotai_ui_request_t inv_bad = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof inv_bad,
        .action = XIAOTAI_UI_ROOM_JOIN_INVITE,
        .invite = {.code = "112233", .password = "12"},
    };
    assert(xiaotai_ui_post(&inv_bad) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_ui_request_t inv_open = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof inv_open,
        .action = XIAOTAI_UI_ROOM_JOIN_INVITE,
        .invite = {.code = "112233", .password = ""},
    };
    assert(xiaotai_ui_post(&inv_open) == XIAOTAI_OK);
    settle();
    assert(s_v3_room_join_calls == 1U && s_v3_last_room_join_pw[0] == '\0' &&
           snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING && snap_now().room_has_password == 0U);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);

    /* A remote close skips the explicit ROOM_LEAVE handler. */
    view_post(XIAOTAI_UI_ROOM_CREATE_OPEN, 0U);
    join_ack();
    view_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
    assert(s_v3_last_capture_tx && snap_now().ptt);
    unsigned before_close = s_v3_set_capture_calls;
    xiaotai_cloud_service_room_signal closed = {.online_generation = 1,
        .kind = XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED, .assignment_version = g_cloud.assigned_room.version};
    strcpy(closed.room_id, g_cloud.assigned_room.id);
    assert(!xiaotai_run(room_job, &closed));
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s_v3_set_capture_calls == before_close + 1 && !s_v3_last_capture_tx);

    /* Both failed release and failed leave must retire the room without
     * first acknowledging PTT-off while the media operation is pending. */
    for (unsigned i = 0; i < 2; ++i) {
        view_post(XIAOTAI_UI_ROOM_CREATE_OPEN, 0U);
        join_ack();
        view_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
        assert(snap_now().ptt);
        s_v3_closing_ptt = s_v3_capture_error = true;
        view_post(i ? XIAOTAI_UI_ROOM_LEAVE : XIAOTAI_UI_ROOM_LISTEN, snap_now().room.generation);
        s_v3_closing_ptt = s_v3_capture_error = false;
        assert(!snap_now().ptt && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    }

    /* 4. SETTING_SET + settings_view + mic_muted gating AI_START + CONTACTS_REFRESH. */
    const uint64_t prev_set_rev = snap_now().settings_revision;
    xiaotai_ui_request_t set_vol = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof set_vol,
        .action = XIAOTAI_UI_SETTING_SET, .muted = (uint8_t)XIAOTAI_UI_SETTING_VOLUME, .value = 80U,
    };
    assert(xiaotai_ui_post(&set_vol) == XIAOTAI_OK);
    settle();
    snap = snap_now();
    assert(snap.volume_percent == 80U && snap.settings_revision > prev_set_rev && s_v3_setting_cb_calls == 1U &&
           s_v3_last_setting_key == XIAOTAI_UI_SETTING_VOLUME && s_v3_last_setting_val == 80U);
    xiaotai_ui_settings_view_t sv = {0};
    assert(xiaotai_ui_settings_view(snap.settings_revision, &sv) == XIAOTAI_OK && sv.volume_percent == 80U);

    /* Mute mic via SETTING_SET -> AI_START disabled! */
    xiaotai_ui_request_t mute_mic = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof mute_mic,
        .action = XIAOTAI_UI_SETTING_SET, .muted = (uint8_t)XIAOTAI_UI_SETTING_MIC_ENABLED, .value = 0U,
    };
    assert(xiaotai_ui_post(&mute_mic) == XIAOTAI_OK);
    settle();
    snap = snap_now();
    assert(snap.mic_muted == 1U && (snap.actions & (UINT64_C(1) << XIAOTAI_UI_AI_START)) == 0U);
    xiaotai_ui_request_t ai_req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof ai_req, .action = XIAOTAI_UI_AI_START,
    };
    assert(xiaotai_ui_post(&ai_req) == XIAOTAI_ERR_INVALID_STATE);
    mute_mic.value = 1U;
    assert(xiaotai_ui_post(&mute_mic) == XIAOTAI_OK);
    settle();
    assert(snap_now().mic_muted == 0U);

    /* Unsupported setting bit in supported_mask must be rejected with NOT_SUPPORTED. */
    xiaotai_ui_settings_view_t restricted = sv;
    restricted.supported_mask &= ~(UINT32_C(1) << XIAOTAI_UI_SETTING_BRIGHTNESS);
    assert(xiaotai_live_set_settings(&restricted) == XIAOTAI_OK);
    xiaotai_ui_request_t set_bright = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof set_bright,
        .action = XIAOTAI_UI_SETTING_SET, .muted = (uint8_t)XIAOTAI_UI_SETTING_BRIGHTNESS, .value = 50U,
    };
    const unsigned cb_before_unsup = s_v3_setting_cb_calls;
    assert(xiaotai_ui_post(&set_bright) == XIAOTAI_ERR_NOT_SUPPORTED);
    settle();
    assert(s_v3_setting_cb_calls == cb_before_unsup);

    /* CONTACTS_REFRESH invokes hook. */
    view_post(XIAOTAI_UI_CONTACTS_REFRESH, 0U);
    assert(s_v3_contacts_refresh_calls == 1U);

    /* 5. network_view & diag_view revision-gated subviews. */
    const xiaotai_ui_network_view_t net_in = {
        .rssi_dbm = -52, .connected = 1U, .has_ipv4 = 1U, .signal_bars = 3U, .cloud_connected = 1U,
        .time_synced = 1U, .channel = 6U, .ssid = "StudioWiFi", .ipv4 = "10.0.0.42",
        .mac = "AA:BB:CC:DD:EE:FF", .service_host = "api.xiaotai.chat",
    };
    assert(xiaotai_live_set_network_info(&net_in) == XIAOTAI_OK);
    const xiaotai_ui_diag_view_t diag_in = {
        .uptime_s = 1234U, .build_number = 77U, .internal_free_bytes = 65536U,
        .internal_min_free_bytes = 32768U, .bulk_free_bytes = 2097152U, .has_external_mem = 1U,
        .bound = 1U, .audio_ready = 1U, .camera_ready = 1U, .firmware_version = "1.2.3-rc.7",
        .device_id = "dev-v3", .ai_role = "小钛",
    };
    assert(xiaotai_live_set_diag_info(&diag_in) == XIAOTAI_OK);
    snap = snap_now();
    xiaotai_ui_network_view_t nv = {0};
    xiaotai_ui_diag_view_t dv = {0};
    assert(xiaotai_ui_network_view(snap.network_revision, &nv) == XIAOTAI_OK && !strcmp(nv.ssid, "StudioWiFi"));
    assert(xiaotai_ui_diag_view(snap.diag_revision, &dv) == XIAOTAI_OK && !strcmp(dv.device_id, "dev-v3"));
    assert(!strcmp(dv.firmware_version, diag_in.firmware_version));

    /* 6. VIEW_TALKBACK_STOP tears down active live view cleanly. */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    snap = snap_now();
    assert(snap.view.state == XIAOTAI_UI_SESSION_ACTIVE && snap.view_talkback == 1U);
    xiaotai_os_host_advance_us(1000000);
    TICK_CHECK(snap_now().view.elapsed_s == snap.view.elapsed_s + 1 && snap_now().revision == snap.revision + 1);
    view_post(XIAOTAI_UI_VIEW_TALKBACK_STOP, snap.view.generation);
    snap = snap_now();
    assert(snap.view.state == XIAOTAI_UI_SESSION_IDLE && snap.view_talkback == 0U && xiaotai_lease_idle());

    /* 7. Binding expiry passthrough (monotonic countdown + expiry to 0) + local-only BIND_REPLAY_CODE. */
    const xiaotai_ui_binding_t bwait = {.generation = 77U, .state = XIAOTAI_UI_BIND_WAITING, .code = "246810"};
    assert(xiaotai_live_set_binding(&bwait) == XIAOTAI_OK);
    const xiaotai_cloud_service_expiry bexp = {.known = true, .remaining_ms = 90000U, .remaining_s = 90U};
    assert(xiaotai_live_set_binding_expiry(&bexp, XIAOTAI_UI_BIND_REASON_NONE) == XIAOTAI_OK);
    snap = snap_now();
    assert(snap.bind_expiry_known == 1U && snap.bind_total_s == 90U && snap.bind_remaining_s >= 88U);
    xiaotai_ui_request_t replay_req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof replay_req,
        .action = XIAOTAI_UI_BIND_REPLAY_CODE, .generation = 77U,
    };
    assert(xiaotai_ui_post_external(&replay_req) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_ui_post(&replay_req) == XIAOTAI_OK);
    settle();
    assert(s_v3_bind_replay_calls == 1U && snap_now().bind_expiry_known == 1U);
    const uint64_t rev = snap_now().revision;
    check_countdown(90, rev);
    xiaotai_os_host_advance_us(1000000);
    check_countdown(89, rev + 1);
    xiaotai_os_host_advance_us(5000000);
    check_countdown(84, rev + 2);
    TICK_CHECK(!xiaotai_live_set_binding(&bwait));
    TICK_CHECK(!xiaotai_live_set_binding_expiry(&bexp, XIAOTAI_UI_BIND_REASON_NONE));
    check_countdown(84, rev + 2);
    xiaotai_os_host_advance_us(84000000);
    check_countdown(0, rev + 3);
    xiaotai_os_host_advance_us(2000000);
    check_countdown(0, rev + 3);

    const xiaotai_ui_binding_t next = {.generation = 78, .state = XIAOTAI_UI_BIND_WAITING, .code = "012345"};
    TICK_CHECK(!xiaotai_live_set_binding(&next));
    snap = snap_now();
    TICK_CHECK(snap.revision > rev + 3 && !snap.bind_expiry_known && !snap.bind_remaining_s);
    TICK_CHECK(!xiaotai_live_set_binding_expiry(NULL, XIAOTAI_UI_BIND_REASON_NONE));
    snap = snap_now();
    xiaotai_os_host_advance_us(2000000);
    TICK_CHECK(snap_now().revision == snap.revision && !snap_now().bind_expiry_known);
    TICK_CHECK(!xiaotai_live_set_binding_expiry(&bexp, XIAOTAI_UI_BIND_REASON_NONE));
    check_countdown(90, snap.revision + 1);
    /* Short expiry reaches 0 purely from monotonic xiaotai_time_us(). */
    const xiaotai_cloud_service_expiry bexp_short = {.known = true, .remaining_ms = 50U, .remaining_s = 1U};
    assert(xiaotai_live_set_binding_expiry(&bexp_short, XIAOTAI_UI_BIND_REASON_NONE) == XIAOTAI_OK);
    snap = snap_now();
    xiaotai_os_host_advance_us(80000);
    check_countdown(0, snap.revision + 1);

    /* 8. Monotonic wall-clock anchor populates time_synced and recent_call timestamp_s without port/clock.h. */
    assert(xiaotai_live_set_wall_clock(false, 0LL) == XIAOTAI_OK);
    assert(snap_now().time_synced == 0U);
    assert(xiaotai_live_set_wall_clock(true, 1770000000000LL) == XIAOTAI_OK);
    snap = snap_now();
    assert(snap.time_synced == 1U);
    assert(xiaotai_ui_network_view(snap.network_revision, &nv) == XIAOTAI_OK && nv.time_synced == 1U);
    const xiaotai_ui_binding_t bbound = {.generation = 78U, .state = XIAOTAI_UI_BOUND};
    assert(xiaotai_live_set_binding(&bbound) == XIAOTAI_OK);
    snap = snap_now();
    xiaotai_os_host_advance_us(2000000);
    TICK_CHECK(!snap.bind_expiry_known && !snap.bind_remaining_s && snap_now().revision == snap.revision);
    xiaotai_ui_request_t wx_dial = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof wx_dial,
        .action = XIAOTAI_UI_WECHAT_AUDIO_DIAL, .generation = snap.contacts_generation, .value = 0U,
    };
    assert(xiaotai_ui_post(&wx_dial) == XIAOTAI_OK);
    settle();
    snap = snap_now();
    assert(snap.call.state == XIAOTAI_UI_CALL_DIALING);
    view_post(XIAOTAI_UI_HANGUP, snap.call.generation);
    snap = snap_now();
    assert(snap.recent_calls_count >= 1U);
    xiaotai_ui_recent_call_t rc_ts = {0};
    assert(xiaotai_ui_recent_call(snap.recent_calls_revision, 0U, &rc_ts) == XIAOTAI_OK);
    assert(rc_ts.timestamp_s >= 1770000000U && rc_ts.timestamp_s <= 1770000060U);
    assert(rc_ts.contact_index_valid == 1U);

    /* 9. Replacing WeChat contacts bumps contacts_generation and invalidates recent_calls indices. */
    const uint64_t prev_book_gen = snap.contacts_generation;
    const uint64_t rc_rev_before = snap.recent_calls_revision;
    const xiaotai_cloud_service_wechat_entry wx_reordered[1] = {
        {.ref = {{1U, 2002U}}, .video_capable = true, .name = "新联系人"},
    };
    assert(xiaotai_live_set_wechat_entries(wx_reordered, 1U) == XIAOTAI_OK);
    snap = snap_now();
    assert(snap.contacts_generation != prev_book_gen);
    assert(snap.recent_calls_revision > rc_rev_before);
    assert(xiaotai_ui_recent_call(snap.recent_calls_revision, 0U, &rc_ts) == XIAOTAI_OK);
    assert(rc_ts.contact_index_valid == 0U && rc_ts.contact_index == 0U);
    /* Stale book generation from before contact reorder MUST be rejected (prevents misdial). */
    xiaotai_ui_request_t stale_wx_dial = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof stale_wx_dial,
        .action = XIAOTAI_UI_WECHAT_AUDIO_DIAL, .generation = prev_book_gen, .value = 0U,
    };
    assert(xiaotai_ui_post(&stale_wx_dial) == XIAOTAI_ERR_INVALID_STATE);

    xiaotai_live_reset();
    xiaotai_framework_reset();
    puts("  [pass] v3_contract_actions_and_subviews");
}
