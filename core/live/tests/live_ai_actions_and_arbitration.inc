// SPDX-License-Identifier: MIT

static xiaotai_cloud_service_voip_contact g_ai313_wx_contact;
static uint8_t g_ai313_wx_dir;
static unsigned g_ai313_wx_calls;
static unsigned reply_busy, end_busy, dial_busy, join_busy, assignment_busy, connect_busy;

static bool platform_busy(unsigned *left)
{
    if (!*left) return false;
    assert(!xiaotai_on_owner());
    --*left;
    return true;
}
static unsigned g_ai313_wx_cancels;
static unsigned g_ai313_room_assign_calls;
static unsigned g_ai313_room_connect_calls;
static uint64_t g_ai313_wx_attempt;
static bool g_ai313_assert_off_owner;
static bool g_ai313_pause_call_req;
static bool g_ai313_pause_room_join;
static bool g_ai313_pause_handoff_cmd;
static bool g_ai313_pause_room_connect;
static bool g_ai313_emit_early_wx_answer;
static bool g_ai313_hold_business_on_early_wx;
static xiaotai_signal_t g_ai313_entered;
static xiaotai_signal_t g_ai313_release;
static xiaotai_signal_t g_ai313_owner_entered;
static xiaotai_signal_t g_ai313_owner_release;
static uint32_t *g_ai313_heap_cs;

static void ai313_hold_owner_job(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&g_ai313_owner_entered);
    assert(xiaotai_signal_take(&g_ai313_owner_release, 3000U));
}

static void ai313_request_direct_restart_owner(void *ctx)
{
    xiaotai_err_t *err = (xiaotai_err_t *)ctx;
    *err = xiaotai_restart_request_direct("test_1539");
}

static xiaotai_cloud_service_voip_signal g_ai313_early_ans;

static xiaotai_err_t ai313_wx_call(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_voip_contact *c,
                                   uint8_t dir, uint64_t attempt)
{
    assert(!xiaotai_on_owner());
    assert(cs && c && attempt);
    if (platform_busy(&dial_busy)) return XIAOTAI_ERR_BUSY;
    g_ai313_wx_contact = *c;
    g_ai313_wx_dir = dir;
    g_ai313_wx_attempt = attempt;
    ++g_ai313_wx_calls;
    if (g_ai313_emit_early_wx_answer) {
        g_ai313_emit_early_wx_answer = false;
        const bool hold_bus = g_ai313_hold_business_on_early_wx;
        g_ai313_hold_business_on_early_wx = false;
        if (hold_bus) atomic_store(&g_cloud.business_held, true);
        /* Simulate cloud_requests.c:867 replaying early VOIP_ANSWERED before voip_call returns! */
        valid_invite = 77U;
        g_ai313_early_ans = (xiaotai_cloud_service_voip_signal){
            .online_gen = 1U,
            .attempt = attempt,
            .kind = XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED,
            .video = dir != XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO, .video_dir = dir, .peer_video = matching_peer(),
            .ref = {.opaque = {1U, 77U}},
            .name = "妈妈",
        };
        assert(xiaotai_run(wx_job, &g_ai313_early_ans) == XIAOTAI_OK);
        xiaotai_delay_ms(40U); /* let owner process early ANSWERED while BUSINESS is held */
        if (hold_bus) atomic_store(&g_cloud.business_held, false);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t ai313_call_request(xiaotai_cloud_service_session *cs, const char *peer, bool video,
                                        char *room, size_t cap)
{
    assert(!xiaotai_on_owner());
    if (g_ai313_pause_call_req) {
        g_ai313_pause_call_req = false;
        xiaotai_signal_give(&g_ai313_entered);
        assert(xiaotai_signal_take(&g_ai313_release, 3000U));
    }
    if (g_ai313_heap_cs) assert(*(const uint32_t *)cs == 0xC10D5E55U);
    return fc_call_request(cs, peer, video, room, cap);
}

static xiaotai_err_t ai313_room_join(xiaotai_cloud_service_session *cs, const char *code, const char *password)
{
    if (g_ai313_assert_off_owner) assert(!xiaotai_on_owner());
    if (platform_busy(&join_busy)) return XIAOTAI_ERR_BUSY;
    if (g_ai313_pause_room_join) {
        g_ai313_pause_room_join = false;
        xiaotai_signal_give(&g_ai313_entered);
        assert(xiaotai_signal_take(&g_ai313_release, 3000U));
    }
    if (g_ai313_heap_cs) assert(*(const uint32_t *)cs == 0xC10D5E55U);
    return fc_room_join(cs, code, password);
}

static xiaotai_err_t ai313_room_assignment(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_room *out)
{
    if (platform_busy(&assignment_busy)) return XIAOTAI_ERR_BUSY;
    ++g_ai313_room_assign_calls;
    return fc_room_assignment(cs, out);
}

static xiaotai_err_t ai313_room_connect(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_link *link,
                                        xiaotai_cloud_service_access *out)
{
    if (platform_busy(&connect_busy)) return XIAOTAI_ERR_BUSY;
    ++g_ai313_room_connect_calls;
    if (g_ai313_pause_room_connect) {
        g_ai313_pause_room_connect = false;
        xiaotai_signal_give(&g_ai313_entered);
        assert(xiaotai_signal_take(&g_ai313_release, 3000U));
    }
    return fc_room_connect(cs, link, out);
}

static xiaotai_err_t ai313_rtc_send_cmd(xiaotai_cloud_service_session *cs, uint64_t gen, uint32_t word,
                                        const uint8_t *payload, size_t len)
{
    if (platform_busy(len == ai_end.size && !memcmp(payload, ai_end.payload, len) ? &end_busy : &reply_busy))
        return XIAOTAI_ERR_BUSY;
    if (g_ai313_pause_handoff_cmd && payload && len > 0U &&
        strstr((const char *)payload, "\"ok\":true") != NULL) {
        g_ai313_pause_handoff_cmd = false;
        xiaotai_signal_give(&g_ai313_entered);
        assert(xiaotai_signal_take(&g_ai313_release, 3000U));
    }
    if (g_ai313_heap_cs) assert(*(const uint32_t *)cs == 0xC10D5E55U);
    const xiaotai_err_t result = fc_rtc_send_command(cs, gen, word, payload, len);
    if (atomic_exchange(&check_reply, false)) assert(atomic_load(&held_audio_gen) == gen);
    return result;
}

static void *ai313_reset_thread(void *arg)
{
    uint32_t *heap_cs = (uint32_t *)arg;
    xiaotai_live_reset();
    if (heap_cs) {
        *heap_cs = 0xDEADBEEFU;
        free(heap_cs);
    }
    return NULL;
}

static xiaotai_err_t ai313_wx_cancel(xiaotai_cloud_service_session *cs, uint64_t attempt)
{
    (void)cs;
    (void)attempt;
    ++g_ai313_wx_cancels;
    g_ai313_wx_attempt = 0U;
    return XIAOTAI_OK;
}

static void ai313_setup(bool with_video_caps)
{
    xiaotai_live_reset();
    boot_env(300U, 400U);
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.voip_call = ai313_wx_call;
    ops.voip_access = wx_access;
    ops.voip_cancel = ai313_wx_cancel;
    ops.voip_reject = xiaotai_live_cloud_ops_production().voip_reject;
    ops.call_request = ai313_call_request;
    ops.room_join = ai313_room_join;
    ops.room_assignment = ai313_room_assignment;
    ops.room_connect = ai313_room_connect;
    ops.rtc_send_command = ai313_rtc_send_cmd;
    ops.rtc_subscribe_video = video_sub;
    ops.room_member_read = read_member;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)&g_cloud, &ops);
    g_ai313_assert_off_owner = true;
    g_ai313_pause_call_req = false;
    g_ai313_pause_room_join = false;
    g_ai313_pause_handoff_cmd = false;
    g_ai313_pause_room_connect = false;
    g_ai313_emit_early_wx_answer = false;
    g_ai313_hold_business_on_early_wx = false;
    g_ai313_wx_cancels = 0U;
    g_ai313_room_assign_calls = 0U;
    g_ai313_room_connect_calls = 0U;
    g_ai313_heap_cs = NULL;

    test_caps = with_video_caps
                    ? (xiaotai_media_video_capabilities_t){.up_mask = 1U << XIAOTAI_VIDEO_H264,
                                                           .down_mask = 1U << XIAOTAI_VIDEO_H264,
                                                           .duplex_mask = 1U,
                                                           .screen_width = 320U,
                                                           .screen_height = 240U}
                    : (xiaotai_media_video_capabilities_t){0};
    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.get_video_capabilities = query_caps;
    xiaotai_live_set_media(&media);
    g_media.preferred = with_video_caps ? XIAOTAI_VIDEO_H264 : XIAOTAI_VIDEO_OFF;
    g_cloud.auto_ai_handshake = true;
    memset(&g_ai313_wx_contact, 0, sizeof g_ai313_wx_contact);
    g_ai313_wx_dir = 0U;
    g_ai313_wx_calls = 0U;
    g_ai313_wx_attempt = 0U;

    const xiaotai_cloud_service_contact contacts[5] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE,
         .id = "dev-living", .peer_video = matching_peer(),
         .name = "客厅",
         .online_known = true,
         .online = true},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE,
         .id = "dev-offline",
         .name = "书房",
         .online_known = true,
         .online = false},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE,
         .id = "dev-dup",
         .name = "小明",
         .online_known = true,
         .online = true},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT,
         .id = "wx-openid-mama", .peer_video = matching_peer(),
         .name = "妈妈"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT,
         .id = "wx-openid-xiaoming",
         .name = "小明"},
    };
    const xiaotai_cloud_service_contact_stats stats = {
        .count = 5U,
        .devices = 3U,
        .wechat = 2U,
        .has_first_wechat = true,
        .first_wechat = {
            .wx_app_id = "wx-app-1",
            .wx_model_id = "wx-model-1",
            .wx_user_openid = "wx-openid-mama",
            .name = "妈妈",
        },
    };
    assert(xiaotai_live_set_book(contacts, 5U, &stats) == XIAOTAI_OK);
}

static uint64_t ai313_start_active_ai(void)
{
    xiaotai_ui_request_t start_ai = make_req(XIAOTAI_UI_AI_START, 0);
    assert(view_enqueue(&start_ai, xiaotai_ui_post) == XIAOTAI_OK);
    settle();
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    g_cloud.cmd_history_count = 0U;
    return g_cloud.last_rtc_gen;
}

static void ai313_timeout_call(uint64_t rtc)
{
    g_cloud.rtc_cmd_err = XIAOTAI_ERR_TIMEOUT;
    feed_ai(rtc,
            "{\"jsonrpc\":\"2.0\",\"id\":\"late\",\"method\":\"device_action\","
            "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
}

static void test_issue_313_ai_voice_control(void)
{
    /* An executing command can still succeed after the wait expires.
     * Do not roll back to ACTIVE or dial an unconfirmed target. */
    ai313_setup(false);
    const uint64_t expired = ai313_start_active_ai();
    atomic_store(&held_audio_gen, 0);
    ai313_timeout_call(expired);
    settle();
    assert(atomic_load(&held_audio_gen) == expired);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(xiaotai_lease_idle() && g_cloud.cmd_history_count == 1U);

    /* 1. AI voice call WeChat contact (default video with video caps):
     *    reply sent BEFORE end_session, AI exits cleanly, dials WeChat contact. */
    ai313_setup(true);
    uint64_t ai_rtc = ai313_start_active_ai();
    const unsigned pumps_before = g_asm.pump_stops;
    const unsigned media_before = g_media.stop_calls;
    atomic_store(&held_audio_gen, 0);
    atomic_store(&check_reply, true);
    reply_busy = end_busy = dial_busy = 2U;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"wx-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"妈妈\"}}}");
    settle();
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.call.state == XIAOTAI_UI_CALL_DIALING);
    assert(strcmp(s.call.peer, "妈妈") == 0);
    assert(!atomic_load(&check_reply));
    assert(g_ai313_wx_calls == 1U && !reply_busy && !end_busy && !dial_busy);
    assert(strcmp(g_ai313_wx_contact.wx_user_openid, "wx-openid-mama") == 0);
    assert(strcmp(g_ai313_wx_contact.wx_app_id, "wx-app-1") == 0);
    assert(strcmp(g_ai313_wx_contact.wx_model_id, "wx-model-1") == 0);
    assert(g_ai313_wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV);
    assert(g_asm.pump_stops > pumps_before && g_media.stop_calls > media_before);
    assert(g_cloud.cmd_history_count >= 2U);
    assert(strstr(g_cloud.cmd_history[0], "\"id\":\"wx-1\"") != NULL &&
           strstr(g_cloud.cmd_history[0], "\"ok\":true") != NULL &&
           strstr(g_cloud.cmd_history[0], "\"contact_type\":\"wechat_voip\"") != NULL);
    assert(strcmp(g_cloud.cmd_history[1], (const char *)ai_end.payload) == 0);

    /* 1b. AI voice call verified WeChat contact on audio-only device + explicit audio. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"wx-2\",\"method\":\"device_action\","
                "\"params\":{\"action\":\"call_wechat\",\"arguments\":{\"contact_name\":\"妈妈\",\"call_type\":\"audio\"}}}");
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.call.state == XIAOTAI_UI_CALL_DIALING);
    assert(g_ai313_wx_calls == 1U && g_ai313_wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO);
    assert(strcmp(g_ai313_wx_contact.wx_user_openid, "wx-openid-mama") == 0);
    assert(strcmp(g_ai313_wx_contact.wx_app_id, "wx-app-1") == 0);

    /* 2. AI voice call Device contact (int JSON-RPC id + BUSY RTC_IDLE drain handoff!). */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.busy_once = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":42,\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\",\"call_type\":\"audio\"}}}");
    settle();
    /* AI exited to IDLE; BUSY drain defers dial until RTC_CLOSED / retry clears slot. */
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    const xiaotai_cloud_service_rtc_event closed_ev = {.generation = ai_rtc,
                                                       .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                       .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&closed_ev) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.call.state == XIAOTAI_UI_CALL_DIALING);
    assert(strcmp(g_cloud.last_dial_peer, "dev-living") == 0 && !g_cloud.last_dial_video);
    assert(g_cloud.cmd_history_count >= 2U);
    assert(strstr(g_cloud.cmd_history[0], "\"id\":42") != NULL &&
           strstr(g_cloud.cmd_history[0], "\"contact_type\":\"device_call\"") != NULL &&
           strstr(g_cloud.cmd_history[0], "\"target_device_id\":\"dev-living\"") != NULL);
    assert(strcmp(g_cloud.cmd_history[1], (const char *)ai_end.payload) == 0);

    /* 2b. Legacy call_intent notification (no id -> no reply, directly end_session + dial). */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"method\":\"call_intent\",\"params\":{\"contact_name\":\"客厅\"}}");
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE && s.call.state == XIAOTAI_UI_CALL_DIALING);
    assert(strcmp(g_cloud.last_dial_peer, "dev-living") == 0);
    assert(g_cloud.cmd_history_count == 1U && strcmp(g_cloud.cmd_history[0], (const char *)ai_end.payload) == 0);

    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.call_request_err = XIAOTAI_FAIL;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"method\":\"call_intent\",\"params\":{\"contact_name\":\"客厅\"}}");
    settle();
    s = snap_now();
    assert(s.call.end_reason == XIAOTAI_UI_CLOUD_FAILED && !s.no_memory && !strcmp(s.call.peer, "客厅"));

    /* 3. AI voice join room by 6-digit code (ai=5 > room=4: AI releases lease first!). */
    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 10};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-631578");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "631578");
    ai_rtc = ai313_start_active_ai();
    const unsigned starts = g_cloud.rtc_start_calls;
    g_cloud.rtc_start_busy = 2U;
    join_busy = assignment_busy = connect_busy = 2U;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"rm-join-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"room_join_by_code\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}");
    for (unsigned i = 0; i < 400 && g_cloud.rtc_start_calls == starts; ++i) xiaotai_delay_ms(5U);
    assert(g_cloud.rtc_start_calls == starts + 1U && !g_cloud.rtc_start_busy);
    settle();
    s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.room.state == XIAOTAI_UI_SESSION_CONNECTING);
    assert(strcmp(s.room_code, "631578") == 0);
    assert(!join_busy && !assignment_busy && !connect_busy);
    assert(g_cloud.room_join_calls == 1U && g_cloud.room_create_calls == 0U);
    assert(strcmp(g_cloud.last_join_code, "631578") == 0 && strcmp(g_cloud.last_join_pass, "0429") == 0);
    assert(g_cloud.cmd_history_count >= 2U);
    assert(strstr(g_cloud.cmd_history[0], "\"id\":\"rm-join-1\"") != NULL &&
           strstr(g_cloud.cmd_history[0], "\"ok\":true") != NULL);
    assert(strstr(g_cloud.cmd_history[0], "0429") == NULL); /* password never echoed in reply */
    assert(strcmp(g_cloud.cmd_history[1], (const char *)ai_end.payload) == 0);
    /* Complete room handshake to ACTIVE! */
    const uint64_t room_rtc = g_cloud.last_rtc_gen;
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);

    /* Security negative during ACTIVE ROOM: 0x2100 leave_room / exit_room MUST NOT leave room! */
    feed_ai(room_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"forb-rm-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"leave_room\",\"arguments\":{}}}");
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"forb-rm-2\",\"method\":\"exit_room\",\"params\":{}}");
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE && g_cloud.room_leave_calls == 0U);

    /* 3b. AI voice join room via tools/call (6-digit code + 4-digit password) + BUSY drain. */
    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 11};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-007123");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "007123");
    ai_rtc = ai313_start_active_ai();
    g_cloud.busy_once = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"rm-open\",\"method\":\"tools/call\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"007123\",\"password\":\"0912\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    const xiaotai_cloud_service_rtc_event closed_rm = {.generation = ai_rtc,
                                                       .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                       .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&closed_rm) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING && strcmp(snap_now().room_code, "007123") == 0);
    assert(strcmp(g_cloud.last_join_code, "007123") == 0 && strcmp(g_cloud.last_join_pass, "0912") == 0);

    /* 4. Error/boundary handling & mandatory security negative tests during ACTIVE AI. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();

    /* 4a. Non-existent contact -> error reply not_found, AI remains ACTIVE. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"err-nf\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"不存在的人\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"err-nf\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"not_found\"") != NULL);

    /* 4b. Ambiguous contact ("小明" exists as both device and WeChat) -> ambiguous_target, AI stays ACTIVE. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"err-amb\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"小明\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"err-amb\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"ambiguous_target\"") != NULL);

    /* 4c. Offline device contact ("书房") -> offline, AI stays ACTIVE. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"err-off\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"书房\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"err-off\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"offline\"") != NULL);

    /* 4d. Illegal/overlong room code & malformed JSON -> rejected safely, AI stays ACTIVE. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"err-rm\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"1234567\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.room_join_calls == 0U);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"err-rm\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"invalid_params\"") != NULL);
    feed_ai(ai_rtc, "{\"bad_json\":");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);

    atomic_store(&held_audio_gen, 0);
    atomic_store(&retry_resume, true);
    /* 4e. Reply send failure MUST abort handoff and restore AI to ACTIVE (no dial, no end_session). */
    g_cloud.cmd_history_count = 0U;
    g_cloud.rtc_cmd_err = XIAOTAI_FAIL;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"fail-tx\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    settle();
    g_cloud.rtc_cmd_err = XIAOTAI_OK;
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(!atomic_load(&held_audio_gen) && !atomic_load(&retry_resume));
    assert(g_cloud.cmd_history_count == 1U); /* only failed reply attempted, never end_session */

    /* 5. MANDATORY SECURITY REDLINE: voice hangup, voice leave_room, create_room, reset, unknown
     *    are strictly FORBIDDEN/REJECTED and NEVER disrupt active sessions. */
    const char *forbidden_cmds[] = {
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-1\",\"method\":\"device_action\",\"params\":{\"name\":\"hangup\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-2\",\"method\":\"device_action\",\"params\":{\"name\":\"end_call\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-3\",\"method\":\"device_action\",\"params\":{\"name\":\"call_hangup\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-4\",\"method\":\"device_action\",\"params\":{\"name\":\"leave_room\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-5\",\"method\":\"device_action\",\"params\":{\"name\":\"exit_room\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-6\",\"method\":\"device_action\",\"params\":{\"name\":\"room_leave\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-7\",\"method\":\"hangup\",\"params\":{}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-8\",\"method\":\"leave_room\",\"params\":{}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-9\",\"method\":\"device_action\",\"params\":{\"name\":\"create_room\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"sec-10\",\"method\":\"device_action\",\"params\":{\"name\":\"factory_reset\",\"arguments\":{}}}",
        "{\"id\":\"sec-11\",\"method\":\"tools/call\",\"params\":{\"name\":\"room_ptt\"}}",
        "{\"id\":\"sec-12\",\"method\":\"ReProvision_WiFi\"}",
        "{\"id\":\"sec-13\",\"method\":\" PTT \"}",
        "{\"id\":\"sec-14\",\"method\":\"device_action\",\"params\":{\"action\":\"call_contact\","
        "\"name\":\"hangup\",\"arguments\":{\"contact_name\":\"客厅\"}}}",
        "{\"id\":\"sec-15\",\"method\":\"tools/call\",\"params\":{\"name\":\"call_contact\","
        "\"arguments\":{\"function\":\" ExIt_RoOm_all \",\"contact_name\":\"客厅\"}}}",
        "{\"id\":\"sec-16\",\"method\":\"tools/call\",\"params\":{\"action\":false,\"tool\":\"reset_device\"}}",
        "{\"id\":\"sec-17\",\"method\":\"tools/call\",\"params\":{\"name\":\"join_room\","
        "\"args\":{\"action\":\"start_ptt\",\"code\":\"bad\"}}}",
    };
    for (size_t i = 0U; i < sizeof(forbidden_cmds) / sizeof(forbidden_cmds[0]); ++i) {
        char expected_id[32];
        snprintf(expected_id, sizeof expected_id, "\"id\":\"sec-%zu\"", i + 1U);
        feed_ai(ai_rtc, forbidden_cmds[i]);
        settle();
        assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
        assert(strstr(g_cloud.last_cmd_payload, expected_id));
        assert(strstr(g_cloud.last_cmd_payload, "\"code\":-32003") != NULL &&
               strstr(g_cloud.last_cmd_payload, "\"status\":\"forbidden\"") != NULL &&
               strstr(g_cloud.last_cmd_payload, "\"ok\":false") != NULL);
    }
    static const char *const other_denied[] = {
        "hang_up", "stop_call", "disconnect_call", "terminate_call", "close_call",
        "voip_hangup", "wechat_hangup", "device_hangup", "quit_room", "leave_intercom",
        "exit_intercom", "room_create", "provisioning", "start_provisioning",
    };
    for (size_t i = 0; i < sizeof other_denied / sizeof other_denied[0]; ++i) {
        char cmd[128], expected_id[32];
        snprintf(expected_id, sizeof expected_id, "\"id\":\"alias-%zu\"", i);
        snprintf(cmd, sizeof cmd, "{%s,\"method\":\"%s_now\"}", expected_id, other_denied[i]);
        feed_ai(ai_rtc, cmd);
        settle();
        assert(strstr(g_cloud.last_cmd_payload, expected_id) && strstr(g_cloud.last_cmd_payload, "\"code\":-32003"));
    }
    /* Allowed through policy, but no custom handler in the default product.
     * The name inside arguments is ordinary data, not a tool selector. */
    feed_ai(ai_rtc, "{\"id\":\"relay\",\"method\":\"tools/call\",\"params\":{\"name\":\"lock_relay\","
                    "\"arguments\":{\"name\":\"hangup\",\"pin\":17}}}");
    settle();
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"relay\"") &&
           strstr(g_cloud.last_cmd_payload, "\"code\":-32601") &&
           !strstr(g_cloud.last_cmd_payload, "\"pin\""));
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"sec-unk\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"reboot_now\",\"arguments\":{}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(strstr(g_cloud.last_cmd_payload, "\"code\":-32601") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"unsupported\"") != NULL);
    assert(g_cloud.call_hangup_calls == 0U && g_cloud.call_cancel_calls == 0U &&
           g_cloud.room_leave_calls == 0U && g_cloud.room_create_calls == 0U);

    /* Permitted selectors still reach the real dispatcher. The nested name
     * is data and must not veto a permitted structured tool. */
    feed_ai(ai_rtc, "{\"id\":\"permitted\",\"method\":\"tools/call\",\"params\":{\"name\":\"call_contact\","
                    "\"arguments\":{\"name\":\"hangup\",\"contact_name\":\"客厅\"}}}");
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && !strcmp(g_cloud.last_dial_peer, "dev-living"));

    /* 5b. Incoming call RINGING during ACTIVE AI: voice call/room rejected as busy AND voice hangup forbidden. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "ring-sec-1",
        .caller_id = "dev-living",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"busy-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"妈妈\"}}}");
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(strstr(g_cloud.last_cmd_payload, "\"status\":\"busy\"") != NULL);
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"sec-ring\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"hangup\",\"arguments\":{}}}");
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.call_hangup_calls == 0U && g_cloud.call_reject_calls == 0U);

    /* Answer the call -> TALKING, then send 0x2100 hangup -> call MUST stay TALKING! */
    xiaotai_ui_request_t ans = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_ui_post(&ans) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    const uint64_t call_rtc = g_cloud.last_rtc_gen;
    feed_ai(call_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"sec-talk-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"hangup\",\"arguments\":{}}}");
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"sec-talk-2\",\"method\":\"end_call\",\"params\":{}}");
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_cloud.call_hangup_calls == 0U);

    xiaotai_live_reset();
    test_caps = (xiaotai_media_video_capabilities_t){0};
    puts("  [pass] issue_313_ai_voice_control");
}

#include "contact_refresh_fixture.h"

static void test_issue_161_wechat_routes(void)
{
    const xiaotai_cloud_service_contact items[] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "book-1", .name = "First"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "book-2", .name = "Second"},
    };
    const xiaotai_cloud_service_contact_stats stats = {
        .wechat = 2U, .has_first_wechat = true,
        .first_wechat = {.wx_app_id = "legacy-app", .wx_model_id = "legacy-model", .wx_user_openid = "legacy-user"},
    };
    ai313_setup(false);
    xiaotai_cloud_service_contact_stats invalid = stats;
    invalid.first_wechat.wx_app_id[0] = (char)0xff;
    assert(!xiaotai_live_set_book(items, 2U, &invalid));
    const uint64_t ai_rtc = ai313_start_active_ai();
    ai161_say_call(ai_rtc, "call_wechat", "book-1");
    assert(!g_ai313_wx_calls && strstr(g_cloud.last_cmd_payload, "route_unavailable"));
    assert(xiaotai_live_set_book(items, 2U, &stats) == XIAOTAI_OK);
    /* The fallback display name is the same on both commits. */
    const uint64_t legacy_book = snap_now().contacts_generation;
    assert(!xiaotai_live_set_book(items, 2U, &stats));
    assert(snap_now().contacts_generation == legacy_book);
    /* Routing rows must not keep another copy of the legacy credentials. */
    const unsigned char *rows = (const unsigned char *)&g_live.wechats;
    const size_t marker_len = sizeof "legacy-" - 1U;
    for (size_t i = 0; i + marker_len <= sizeof g_live.wechats; ++i) {
        assert(memcmp(rows + i, "legacy-", marker_len) != 0);
    }
    assert(sizeof g_live.wechats[0] < sizeof stats.first_wechat);
    ai161_say_call(ai_rtc, "call_wechat", "book-2");
    assert(g_ai313_wx_calls == 0U && strstr(g_cloud.last_cmd_payload, "route_unavailable"));
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"mismatch\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_wechat\",\"arguments\":{\"contact_name\":\"Second\",\"target_id\":\"legacy-user\"}}}");
    settle();
    assert(g_ai313_wx_calls == 0U && strstr(g_cloud.last_cmd_payload, "not_found"));
    g_cloud.cmd_history_count = 0U;
    ai161_say_call(ai_rtc, "call_wechat", "legacy-user");
    assert(g_ai313_wx_calls == 1U && !strcmp(g_ai313_wx_contact.wx_user_openid, "legacy-user"));
    assert(!strcmp(g_ai313_wx_contact.name, "First") && !strcmp(snap_now().call.peer, "First"));
    assert(g_cloud.cmd_history_count >= 2U && !strstr(g_cloud.cmd_history[0], "legacy-"));
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    xiaotai_ui_recent_call_t recent;
    assert(!xiaotai_ui_recent_call(snap_now().recent_calls_revision, 0, &recent));
    assert(recent.is_wechat && recent.contact_index_valid && !recent.contact_index && !strcmp(recent.peer, "First"));

    /* Skipping an invalid first ID must not give its credentials to the second row. */
    ai313_setup(false);
    const xiaotai_cloud_service_contact skipped[] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT}, items[1],
    };
    assert(xiaotai_live_set_book(skipped, 2U, &stats) == XIAOTAI_OK);
    g_ai313_assert_off_owner = false;
    post_owner(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    settle();
    assert(g_ai313_wx_calls == 0U && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);

    /* The first contact can also arrive without any list rows. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(NULL, 0U, &stats) == XIAOTAI_OK);
    g_ai313_assert_off_owner = false;
    post_owner(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    settle();
    assert(g_ai313_wx_calls == 1U && !strcmp(g_ai313_wx_contact.wx_model_id, "legacy-model"));

    ai313_setup(false);
    const xiaotai_cloud_service_voip_contact empty = {0};
    const xiaotai_cloud_service_wechat_entry replacement = {.ref = {{5U, 1U}}, .name = "First"};
    assert(xiaotai_live_set_wechat_entries(&replacement, 1U) == XIAOTAI_OK);
    assert(!memcmp(&g_live.first_wechat, &empty, sizeof empty));
    assert(xiaotai_live_set_book(items, 2U, &stats) == XIAOTAI_OK);
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    settle();
    assert(!memcmp(&g_live.first_wechat, &empty, sizeof empty));
}

/* #161: the contacts book keeps as many entries as the build has room for, and
 * a call by voice never picks a kept contact whose name an entry left out also
 * carries. Runs once per capacity (CMakeLists.txt). */
static void test_issue_161_book_capacity(void)
{
#ifdef CONFIG_XIAOTAI_DESK_CONTACTS_MAX
    enum { KEPT = CONFIG_XIAOTAI_DESK_CONTACTS_MAX };
#else
    enum { KEPT = 64 };
#endif
    enum { EACH = KEPT + 3 };
    static xiaotai_cloud_service_contact items[2 * EACH];
    ai313_setup(false);
    memset(items, 0, sizeof items);
    for (unsigned i = 0U; i < EACH; ++i) {
        items[i].source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE;
        items[i].online_known = items[i].online = true;
        snprintf(items[i].id, sizeof items[i].id, "dev-%u", i);
        snprintf(items[i].name, sizeof items[i].name, "Room %u", i);
        items[EACH + i].source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT;
        snprintf(items[EACH + i].id, sizeof items[i].id, "wx-%u", i);
        snprintf(items[EACH + i].name, sizeof items[i].name, "Friend %u", i);
    }
    /* Left out: a device named like device 1, one named like WeChat contact 0,
     * one named like the ID of device 4, and a WeChat contact named like device 2. */
    snprintf(items[KEPT].name, sizeof items[0].name, "room1");
    snprintf(items[KEPT + 1].name, sizeof items[0].name, "Friend 0");
    snprintf(items[KEPT + 2].name, sizeof items[0].name, "dev-4");
    snprintf(items[EACH + KEPT].name, sizeof items[0].name, "ROOM 2");
    const xiaotai_cloud_service_contact_stats stats = {
        .count = 2U * EACH,
        .devices = EACH,
        .wechat = EACH,
        .has_first_wechat = true,
        .first_wechat = {.wx_app_id = "app", .wx_model_id = "model", .wx_user_openid = "wx-0", .name = "Friend 0"},
    };
    assert(xiaotai_live_set_book(items, 2U * EACH, &stats) == XIAOTAI_OK);

    /* Devices do not use up the room of WeChat contacts, nor the other way round. */
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.device_count == KEPT && s.wechat_count == EACH);
    assert(g_live.wechat_entry_count == KEPT);
    assert(sizeof g_live.devices / sizeof g_live.devices[0] == KEPT);
    assert(sizeof g_live.wechats / sizeof g_live.wechats[0] == KEPT);
    xiaotai_ui_contact_t shown = {0};
    char last[32];
    snprintf(last, sizeof last, "Room %u", KEPT - 1U);
    assert(xiaotai_ui_contact(s.contacts_generation, KEPT - 1U, &shown) == XIAOTAI_OK && !strcmp(shown.name, last));
    assert(xiaotai_ui_contact(s.contacts_generation, KEPT, &shown) == XIAOTAI_ERR_NOT_FOUND);

    const uint64_t ai_rtc = ai313_start_active_ai();
    ai161_say_call(ai_rtc, "call_contact", "Room 1");
    assert(ai161_refused_as_ambiguous());
    ai161_say_call(ai_rtc, "call_device", "Room 1");
    assert(ai161_refused_as_ambiguous());
    ai161_say_call(ai_rtc, "call_contact", "Room 2");
    assert(ai161_refused_as_ambiguous());
    ai161_say_call(ai_rtc, "call_contact", "Friend 0");
    assert(ai161_refused_as_ambiguous());
    assert(g_cloud.last_dial_peer[0] == '\0' && g_ai313_wx_calls == 0U);

    /* The list that WeChat calls are made from replaces the one above. Now the
     * contact left out is named like device 3, no longer like device 2. */
    static xiaotai_cloud_service_wechat_entry entries[EACH];
    memset(entries, 0, sizeof entries);
    for (unsigned i = 0U; i < EACH; ++i) {
        entries[i].ref.opaque[0] = 1U;
        entries[i].ref.opaque[1] = i + 1U;
        snprintf(entries[i].name, sizeof entries[i].name, "Friend %u", i);
    }
    snprintf(entries[KEPT].name, sizeof entries[0].name, "ROOM 3");
    assert(xiaotai_live_set_wechat_entries(entries, EACH) == XIAOTAI_OK);
    const xiaotai_ui_snapshot_t w = snap_now();
    assert(w.device_count == KEPT && w.wechat_count == KEPT && g_live.wechat_entry_count == KEPT);
    xiaotai_ui_wechat_contact_t friend = {0};
    snprintf(last, sizeof last, "Friend %u", KEPT - 1U);
    assert(xiaotai_ui_wechat_contact(w.wechat_contacts_revision, KEPT - 1U, &friend) == XIAOTAI_OK &&
           !strcmp(friend.name, last));
    assert(xiaotai_ui_wechat_contact(w.wechat_contacts_revision, KEPT, &friend) == XIAOTAI_ERR_NOT_FOUND);
    ai161_say_call(ai_rtc, "call_contact", "Room 3");
    assert(ai161_refused_as_ambiguous());
    ai161_say_call(ai_rtc, "call_contact", "Room 1");
    assert(ai161_refused_as_ambiguous());
    ai161_say_call(ai_rtc, "call_contact", "Friend 0");
    assert(ai161_refused_as_ambiguous());

    /* Asked for the device, the WeChat contact left out does not matter. */
    ai161_say_call(ai_rtc, "call_device", "Room 3");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && !strcmp(g_cloud.last_dial_peer, "dev-3"));

    /* Nor does the device left out when asked for the WeChat contact. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(items, 2U * EACH, &stats) == XIAOTAI_OK);
    ai161_say_call(ai313_start_active_ai(), "call_wechat", "Friend 0");
    assert(g_ai313_wx_calls == 1U && !strcmp(g_ai313_wx_contact.wx_user_openid, "wx-0"));

    /* An ID given as the name is not a shared name. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(items, 2U * EACH, &stats) == XIAOTAI_OK);
    ai161_say_call(ai313_start_active_ai(), "call_contact", "dev-4");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && !strcmp(g_cloud.last_dial_peer, "dev-4"));

    /* The quick call still reaches the first WeChat contact. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(items, 2U * EACH, &stats) == XIAOTAI_OK);
    g_ai313_assert_off_owner = false;
    const xiaotai_ui_request_t quick = make_req(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    /* Cloud/media setup queues passive-view reconciliation. Drain it before
     * the nonblocking post, keeping the original book generation. */
    settle();
    ASSERT_HOST(xiaotai_ui_post(&quick) == XIAOTAI_OK);
    settle();
    assert(g_ai313_wx_calls == 1U && !strcmp(g_ai313_wx_contact.wx_user_openid, "wx-0"));

    /* A device left out can still call: its ID stands in for the name. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(items, 2U * EACH, &stats) == XIAOTAI_OK);
    xiaotai_cloud_service_call_signal incoming = {
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .online_generation = 1U, .room_id = "room-left-out"};
    snprintf(incoming.caller_id, sizeof incoming.caller_id, "dev-%u", (unsigned)KEPT);
    assert(xiaotai_live_feed_call_signal(&incoming) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && !strcmp(snap_now().call.peer, incoming.caller_id));

    /* Going offline forgets the book, the names left out included. */
    assert(live_name_left_out(&g_live.left_out_devices, "friend0"));
    assert(live_name_left_out(&g_live.left_out_wechats, "room2"));
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    settle();
    assert(!live_name_left_out(&g_live.left_out_devices, "friend0"));
    assert(!live_name_left_out(&g_live.left_out_wechats, "room2"));

    /* The same contacts without the ones left out: nothing is ambiguous. */
    ai313_setup(false);
    assert(xiaotai_live_set_book(items, KEPT, NULL) == XIAOTAI_OK);
    ai161_say_call(ai313_start_active_ai(), "call_contact", "Room 1");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && !strcmp(g_cloud.last_dial_peer, "dev-1"));
}

static void test_issue_313_p0_p1_regressions(void)
{
    /* R1 (P1): Missing 4-digit room password MUST be rejected immediately without
     * replying ok or exiting AI, matching cloud_requests.c contract. */
    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 20};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-007123");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "007123");
    uint64_t ai_rtc = ai313_start_active_ai();
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"rm-nopw\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"007123\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.room_join_calls == 0U);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"rm-nopw\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"ok\":false") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"password_required\"") != NULL);

    /* R2 (P1): 2nd WeChat contact without its own VoIP route MUST NOT borrow first_wechat's
     * wx_app_id/wx_model_id or guess openid from device_id. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"wx-noroute\",\"method\":\"device_action\","
                "\"params\":{\"action\":\"call_wechat\",\"arguments\":{\"contact_name\":\"小明\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_ai313_wx_calls == 0U);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"wx-noroute\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"route_unavailable\"") != NULL);

    /* R3 (P1): call_device MUST NOT dial a WeChat contact ("妈妈"). */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"cd-wx\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_device\",\"arguments\":{\"contact_name\":\"妈妈\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_ai313_wx_calls == 0U);
    assert(strstr(g_cloud.last_cmd_payload, "\"id\":\"cd-wx\"") != NULL &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"not_found\"") != NULL);

    /* R4 (P1): Answer preemption during AI BUSY RTC drain MUST NOT be swallowed by old AI handoff. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"pre-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\",\"call_type\":\"audio\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "ring-preempt-ai",
        .caller_id = "dev-living",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    xiaotai_ui_request_t ans = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_ui_post(&ans) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);
    /* Delivering RTC_CLOSED for old ai_rtc MUST complete the incoming answer (TALKING),
     * NEVER dial the stale AI handoff target! */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const xiaotai_cloud_service_rtc_event closed_pre = {.generation = ai_rtc,
                                                        .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                        .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&closed_pre) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && snap_now().call.incoming == 1U);

    /* R5 (P1): Offline/online_gen change during BUSY drain MUST cancel stale AI handoff. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"off-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\",\"call_type\":\"audio\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const xiaotai_cloud_service_rtc_event closed_off = {.generation = ai_rtc,
                                                        .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                        .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&closed_off) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);

    /* R6 (P1): Remote RTC_CLOSED during ENDING + reply failure MUST NOT bounce back to ACTIVE! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_cmd_err = XIAOTAI_FAIL;
    const xiaotai_cloud_service_rtc_event ai_closed = {.generation = ai_rtc,
                                                       .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                       .result = XIAOTAI_FAIL};
    /* Trigger handoff (enters ENDING) and immediately deliver remote RTC_CLOSED on owner. */
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"dead-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_live_feed_rtc_event(&ai_closed) == XIAOTAI_OK);
    settle();
    g_cloud.rtc_cmd_err = XIAOTAI_OK;
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* R4b (P1): Immediate recheck_draining_rtc_owner() succeeding during answer preemption
     * MUST clear stale AI handoff target & password so a late RTC_CLOSED never fires it! */
    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 21};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-007123");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "007123");
    ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"pre-rc\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"007123\",\"password\":\"1234\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    /* Release BUSY -> recheck_draining_rtc_owner() succeeds immediately on ANSWER. */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const xiaotai_cloud_service_call_signal inc2 = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "ring-recheck",
        .caller_id = "dev-living",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc2) == XIAOTAI_OK);
    settle();
    xiaotai_ui_request_t ans2 = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_ui_post(&ans2) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    xiaotai_ui_request_t hup2 = make_req(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(xiaotai_ui_post(&hup2) == XIAOTAI_OK);
    const xiaotai_cloud_service_rtc_event late_closed = {.generation = ai_rtc,
                                                         .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                         .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&late_closed) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && g_cloud.room_join_calls == 0U);

    /* R7 (P1): Queued AI_STOP during ENDING cancels & wipes pending handoff (never dials). */
    assert(xiaotai_signal_init(&g_ai313_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_release) == XIAOTAI_OK);
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_handoff_cmd = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"stop-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    xiaotai_ui_request_t stop_ai = make_req(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    assert(xiaotai_ui_post(&stop_ai) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.last_dial_peer[0] == '\0');

    /* R8 (P1): Queue-full (s_fail_worker_run) during AI tool handoff -> owner watchdog
     * MUST complete both handoff reply and off-owner target dial without wedging in ENDING! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    s_test_main_tid = pthread_self();
    atomic_store(&s_fail_worker_run, true);
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"qfull-1\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\",\"call_type\":\"audio\"}}}");
    const int64_t dl_qf = xiaotai_time_us() + 2000000LL;
    while (snap_now().call.state != XIAOTAI_UI_CALL_DIALING && xiaotai_time_us() < dl_qf) {
        xiaotai_delay_ms(10U);
    }
    atomic_store(&s_fail_worker_run, false);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && strcmp(g_cloud.last_dial_peer, "dev-living") == 0);

    /* R9 (P1): Forbidden prefix variants & forbidden-priority override return -32003;
     * invalid JSON-RPC id is rejected without executing call/room. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    const char *extra_forbidden[] = {
        "{\"jsonrpc\":\"2.0\",\"id\":\"fp-1\",\"method\":\"device_action\",\"params\":{\"name\":\"hangup_wechat\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"fp-2\",\"method\":\"device_action\",\"params\":{\"name\":\"leave_room_now\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"fp-3\",\"method\":\"device_action\",\"params\":{\"name\":\"room_exit_all\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"fp-4\",\"method\":\"hangup\",\"params\":{\"action\":\"call_contact\",\"contact_name\":\"客厅\"}}",
    };
    for (size_t i = 0U; i < sizeof(extra_forbidden) / sizeof(extra_forbidden[0]); ++i) {
        feed_ai(ai_rtc, extra_forbidden[i]);
        settle();
        assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
        assert(strstr(g_cloud.last_cmd_payload, "\"code\":-32003") != NULL &&
               strstr(g_cloud.last_cmd_payload, "\"status\":\"forbidden\"") != NULL);
    }
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":true,\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);

    /* R10 (P0 UAF + Off-Owner HTTP): Concurrent xiaotai_live_reset() + immediate free(cs)
     * while AI handoff target HTTP (call_request & room_join) is in-flight on worker.
     * Under ASan+UBSan+LSan, missing enter_operation/s_view_depth barrier triggers instant UAF. */
    for (unsigned round = 0U; round < 2U; ++round) {
        ai313_setup(false);
        g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 30U + round};
        snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-631578");
        snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "631578");
        uint32_t *heap_cs = (uint32_t *)malloc(sizeof(*heap_cs));
        assert(heap_cs != NULL);
        *heap_cs = 0xC10D5E55U;
        g_ai313_heap_cs = heap_cs;

        xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
        ops.voip_call = ai313_wx_call;
        ops.voip_access = wx_access;
        ops.voip_cancel = ai313_wx_cancel;
        ops.voip_reject = xiaotai_live_cloud_ops_production().voip_reject;
        ops.call_request = ai313_call_request;
        ops.room_join = ai313_room_join;
        ops.rtc_send_command = ai313_rtc_send_cmd;
        ops.rtc_subscribe_video = video_sub;
        ops.room_member_read = read_member;
        xiaotai_live_set_cloud((xiaotai_cloud_service_session *)heap_cs, &ops);

        ai_rtc = ai313_start_active_ai();
        if (round == 0U) {
            g_ai313_pause_call_req = true;
            feed_ai(ai_rtc,
                        "{\"jsonrpc\":\"2.0\",\"id\":\"p0-call\",\"method\":\"device_action\","
                        "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
        } else {
            g_ai313_pause_room_join = true;
            feed_ai(ai_rtc,
                        "{\"jsonrpc\":\"2.0\",\"id\":\"p0-room\",\"method\":\"device_action\","
                        "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}");
        }
        assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
        pthread_t rtid;
        assert(pthread_create(&rtid, NULL, ai313_reset_thread, heap_cs) == 0);
        xiaotai_delay_ms(30U); /* give reset thread time to enter barrier wait */
        xiaotai_signal_give(&g_ai313_release);
        assert(pthread_join(rtid, NULL) == 0);
        g_ai313_heap_cs = NULL;
        assert(xiaotai_lease_idle());
    }

    xiaotai_signal_deinit(&g_ai313_entered);
    xiaotai_signal_deinit(&g_ai313_release);
    g_ai313_assert_off_owner = false;
    xiaotai_live_reset();
    test_caps = (xiaotai_media_video_capabilities_t){0};
    puts("  [pass] issue_313_p0_p1_regressions");
}

static void test_issue_313_commit3_regressions(void)
{
    assert(xiaotai_signal_init(&g_ai313_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);

    /* C3-1 (R7 deterministic CI root cause):
     * AI_STOP queued while owner is busy, then ai_io_worker completes handoff
     * BEFORE owner dispatches AI_STOP. Must NOT dial target! */
    ai313_setup(false);
    uint64_t ai_rtc = ai313_start_active_ai();
    g_ai313_pause_handoff_cmd = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-r7\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    xiaotai_ui_request_t stop_ai = make_req(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    assert(xiaotai_ui_post(&stop_ai) == XIAOTAI_OK);
    /* Release ai_io_worker while owner is STILL held, so worker sets ai_handoff_done_pending first! */
    xiaotai_signal_give(&g_ai313_release);
    xiaotai_delay_ms(40U);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.last_dial_peer[0] == '\0');
    assert(xiaotai_lease_idle());

    /* C3-2 (Deterministic RTC_CLOSED before reply-fail consumption):
     * RTC_CLOSED enqueued while owner is busy, then worker sets ai_handoff_done_pending + reply_failed
     * BEFORE owner runs rtc_event_job. Must NEVER bounce dead AI back to ACTIVE! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_cmd_err = XIAOTAI_FAIL;
    g_ai313_pause_handoff_cmd = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-closed\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    const xiaotai_cloud_service_rtc_event closed_dead = {.generation = ai_rtc,
                                                         .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
                                                         .result = XIAOTAI_FAIL};
    assert(xiaotai_live_feed_rtc_event(&closed_dead) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_release);
    xiaotai_delay_ms(40U);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    g_cloud.rtc_cmd_err = XIAOTAI_OK;
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* C3-3 (1681/1539): Answer preemption clears pending handoff, then activity_begin fails
     * during ENDING (e.g. direct restart pending does not revoke AI yet causes
     * xiaotai_activity_begin to return BUSY) -> AI MUST NOT wedge in ENDING! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_handoff_cmd = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-1539\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    const xiaotai_cloud_service_call_signal inc_blk = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "ring-blk-1539",
        .caller_id = "dev-living",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc_blk) == XIAOTAI_OK);
    owner_ping_only();
    /* Direct restart with a restart hold does NOT revoke AI (stays ENDING),
     * yet makes xiaotai_activity_begin(&call_act) at line 1539 return XIAOTAI_ERR_BUSY! */
    xiaotai_restart_hold();
    xiaotai_err_t rerr = XIAOTAI_FAIL;
    assert(xiaotai_run(ai313_request_direct_restart_owner, &rerr) == XIAOTAI_OK);
    owner_ping_only();
    assert(rerr == XIAOTAI_OK);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ENDING);
    xiaotai_ui_request_t ans_blk = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_ui_post(&ans_blk) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE &&
           snap_now().call.end_reason == XIAOTAI_UI_HANDOVER_FAILED);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    xiaotai_live_reset();
    xiaotai_framework_reset();
    xiaotai_restart_release();

    /* C3-4 (4295/4996/4514-4538): HANGUP before async device call_request returns MUST send
     * call_cancel compensation once call_request finishes with a room! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_call_req = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-hup\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
    xiaotai_ui_request_t hup_early = make_req(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(xiaotai_ui_post(&hup_early) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(g_cloud.call_cancel_calls == 1U);
    assert(xiaotai_lease_idle());

    /* C3-5 (3981/4509-4536, cf. cloud_requests.c:867): Early VOIP_ANSWERED arriving BEFORE
     * voip_call returns MUST be accepted (transitioning to CONNECTING) and NEVER cancelled
     * when voip_call subsequently returns OK! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_emit_early_wx_answer = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-wx-early\",\"method\":\"device_action\","
                "\"params\":{\"action\":\"call_wechat\",\"arguments\":{\"contact_name\":\"妈妈\",\"call_type\":\"audio\"}}}");
    settle();
    assert(g_ai313_wx_calls == 1U);
    assert(g_ai313_wx_cancels == 0U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_ai313_wx_cancels == 0U);

    /* C3-6 (2677-2707): Room cancelled while room_join is in-flight MUST abort immediately,
     * NEVER call room_assignment/room_connect and NEVER write active_room! */
    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 40};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-631578");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "631578");
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_room_join = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-rm-cancel\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    xiaotai_ui_request_t leave_rm = make_req(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(xiaotai_ui_post(&leave_rm) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(g_ai313_room_assign_calls == 0U && g_ai313_room_connect_calls == 0U);
    assert(g_cloud.room_leave_calls == 0U && xiaotai_lease_idle());

    /* C3-7 (2624/2667/4533/4588): Offline during async dial & async room MUST release
     * pre-acquired ③ activity lease so subsequent sessions are NOT deadlocked! */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_call_req = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-off-dial\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());

    ai313_setup(false);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 41};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-631578");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "631578");
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_room_join = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-off-room\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_ai313_room_assign_calls == 0U && g_ai313_room_connect_calls == 0U);

    /* C3-8 (4258/4284/1356): Deadline written BEFORE timer start -> short dial timeout
     * fires reliably (never dropped as stale) and cleans up lease + cancels late room. */
    ai313_setup(false);
    ai_rtc = ai313_start_active_ai();
    g_ai313_pause_call_req = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"c3-dl\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
    /* Wait past ring_timeout_ms (300ms) while call_request is still in-flight. */
    xiaotai_delay_ms(380U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE &&
           snap_now().call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT);
    xiaotai_signal_give(&g_ai313_release);
    settle();
    assert(g_cloud.call_cancel_calls == 1U && xiaotai_lease_idle());

    xiaotai_signal_deinit(&g_ai313_entered);
    xiaotai_signal_deinit(&g_ai313_release);
    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    g_ai313_assert_off_owner = false;
    xiaotai_live_reset();
    test_caps = (xiaotai_media_video_capabilities_t){0};
    puts("  [pass] issue_313_commit3_regressions");
}

typedef struct {
    atomic_uint reprov_calls;
    atomic_uint reset_calls;
    xiaotai_err_t reprov_err;
    xiaotai_err_t reset_err;
    bool pause_reprov;
    bool pause_reset;
    bool observed_snap_ok;
    bool observed_reprov_bit_clear;
    bool observed_reset_bit_clear;
    bool observed_no_activity;
    xiaotai_signal_t entered;
    xiaotai_signal_t release;
} sys_hook_fixture_t;

static xiaotai_err_t fake_sys_reprovision(void *ctx)
{
    sys_hook_fixture_t *f = (sys_hook_fixture_t *)ctx;
    atomic_fetch_add(&f->reprov_calls, 1U);
    /* Verify live_lock is NOT held during callback and bit 25 is cleared while running. */
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
    if (xiaotai_ui_snapshot(&s) == XIAOTAI_OK) {
        f->observed_snap_ok = true;
        f->observed_reprov_bit_clear = (s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) == 0U;
    }
    f->observed_no_activity = xiaotai_lease_idle();
    if (f->pause_reprov) {
        xiaotai_signal_give(&f->entered);
        (void)xiaotai_signal_take(&f->release, 5000U);
    }
    return f->reprov_err;
}

static xiaotai_err_t fake_sys_factory_reset(void *ctx)
{
    sys_hook_fixture_t *f = (sys_hook_fixture_t *)ctx;
    atomic_fetch_add(&f->reset_calls, 1U);
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
    if (xiaotai_ui_snapshot(&s) == XIAOTAI_OK) {
        f->observed_snap_ok = true;
        f->observed_reprov_bit_clear = (s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) == 0U;
        f->observed_reset_bit_clear = (s.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) == 0U;
    }
    f->observed_no_activity = xiaotai_lease_idle();
    if (f->pause_reset) {
        xiaotai_signal_give(&f->entered);
        (void)xiaotai_signal_take(&f->release, 5000U);
    }
    return f->reset_err;
}

static void concurrent_live_reset_task(void *arg)
{
    xiaotai_signal_t *done = (xiaotai_signal_t *)arg;
    xiaotai_live_reset();
    xiaotai_signal_give(done);
    xiaotai_task_exit();
}

static void test_issue_313_actions_25_26_27_full(void)
{
    sys_hook_fixture_t fix = {0};
    assert(xiaotai_signal_init(&fix.entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&fix.release) == XIAOTAI_OK);
    const xiaotai_live_system_hooks_t sys_hooks = {
        .reprovision = fake_sys_reprovision,
        .factory_reset = fake_sys_factory_reset,
        .ctx = &fix,
    };

    boot_env(300U, 300U);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);

    /* 1. External post of REPROVISION(25) and FACTORY_RESET(26) MUST strictly return NOT_ALLOWED
     * even before hooks are installed, and malformed payloads MUST return INVALID_ARG. */
    xiaotai_ui_request_t req_reprov = make_req(XIAOTAI_UI_REPROVISION, 0U);
    xiaotai_ui_request_t req_reset = make_req(XIAOTAI_UI_FACTORY_RESET, 0U);
    xiaotai_ui_request_t req_join_assigned = make_req(XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0U);
    assert(xiaotai_ui_post_external(&req_reprov) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_ui_post_external(&req_reset) == XIAOTAI_ERR_NOT_ALLOWED);

    const uint8_t checked_actions[3] = {
        XIAOTAI_UI_REPROVISION, XIAOTAI_UI_FACTORY_RESET, XIAOTAI_UI_ROOM_JOIN_ASSIGNED
    };
    for (unsigned i = 0U; i < 3U; ++i) {
        xiaotai_ui_request_t bad = make_req(checked_actions[i], 1U);
        assert(xiaotai_ui_post(&bad) == XIAOTAI_ERR_INVALID_ARG);
        bad = make_req(checked_actions[i], 0U);
        bad.value = 1U;
        assert(xiaotai_ui_post(&bad) == XIAOTAI_ERR_INVALID_ARG);
        bad = make_req(checked_actions[i], 0U);
        bad.muted = 1U;
        assert(xiaotai_ui_post(&bad) == XIAOTAI_ERR_INVALID_ARG);
        bad = make_req(checked_actions[i], 0U);
        bad.invite.code[0] = '1';
        assert(xiaotai_ui_post(&bad) == XIAOTAI_ERR_INVALID_ARG);
        bad = make_req(checked_actions[i], 0U);
        bad.reserved[0] = 1U;
        assert(xiaotai_ui_post(&bad) == XIAOTAI_ERR_INVALID_ARG);
    }

    /* 2. Without system hooks installed, action bits 25 and 26 MUST be 0 and local post MUST
     * return INVALID_STATE. */
    xiaotai_ui_snapshot_t s = snap_now();
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) == 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) == 0U);
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_ERR_INVALID_STATE);

    /* 3. Install system hooks -> bits 25 & 26 become enabled; external post STILL NOT_ALLOWED. */
    xiaotai_live_set_system_hooks(&sys_hooks);
    s = snap_now();
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U);
    assert(xiaotai_ui_post_external(&req_reprov) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_ui_post_external(&req_reset) == XIAOTAI_ERR_NOT_ALLOWED);

    /* 4. REPROVISION gated out during active call (RINGING), enabled again after REJECT;
     * when idle or during AI session, cleanly winds down AI and invokes hook off live_lock. */
    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "call-reprov-gate",
        .caller_id = "peer-1",
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_RINGING);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) == 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U);
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_ui_request_t rej = make_req(XIAOTAI_UI_REJECT, s.call.generation);
    assert(xiaotai_ui_post(&rej) == XIAOTAI_OK);
    settle();
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) != 0U);

    /* Trigger REPROVISION while AI is active -> tears down AI & releases ③ lease before hook. */
    xiaotai_ui_request_t ai_start = make_req(XIAOTAI_UI_AI_START, 0U);
    assert(xiaotai_ui_post(&ai_start) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && !xiaotai_lease_idle());
    fix.reprov_err = XIAOTAI_ERR_BUSY;
    const uint32_t fail_before = snap_now().last_failures;
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_OK);
    settle();
    assert(atomic_load(&fix.reprov_calls) == 1U);
    assert(fix.observed_snap_ok && fix.observed_reprov_bit_clear && fix.observed_no_activity);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(snap_now().last_failures == fail_before + 1U);
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) != 0U);

    /* Retry REPROVISION with OK -> succeeds cleanly. */
    fix.reprov_err = XIAOTAI_OK;
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_OK);
    settle();
    assert(atomic_load(&fix.reprov_calls) == 2U);

    /* 5. ROOM_JOIN_ASSIGNED(27) without assigned room MUST NOT call room_create, clears stale
     * room_code, increments last_failures, and stays IDLE with zero activity lease leaked. */
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 9, .id = "old", .code = "111222"};
    xiaotai_ui_request_t sync_req = make_req(XIAOTAI_UI_ROOM_SYNC, 0U);
    assert(xiaotai_ui_post(&sync_req) == XIAOTAI_OK);
    settle();
    assert(strcmp(snap_now().room_code, "111222") == 0);

    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = false, .version = 10};
    g_cloud.room_create_calls = 0U;
    g_cloud.room_assignment_calls = 0U;
    const uint32_t room_fails_before = snap_now().last_failures;
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) != 0U);
    assert(xiaotai_ui_post(&req_join_assigned) == XIAOTAI_OK);
    settle();
    assert(g_cloud.room_assignment_calls == 1U);
    assert(g_cloud.room_create_calls == 0U);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && snap_now().room_code[0] == '\0');
    assert(snap_now().last_failures == room_fails_before + 1U && xiaotai_lease_idle());

    /* 6. ROOM_JOIN_ASSIGNED(27) with pre-assigned room joins cleanly (room_create_calls == 0),
     * including preempting active live_view (room=4 > view=3)! */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 12};
    snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-assigned-42");
    snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "424242");
    g_cloud.room_create_calls = 0U;
    g_cloud.room_assignment_calls = 0U;
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) != 0U);
    assert(xiaotai_ui_post_external(&req_join_assigned) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.room_assignment_calls == 1U && g_cloud.room_create_calls == 0U);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING &&
           strcmp(snap_now().room_code, "424242") == 0);
    xiaotai_ui_request_t leave_r = make_req(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(xiaotai_ui_post(&leave_r) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 7. Regression check: XIAOTAI_UI_ROOM_JOIN(9) without assigned room STILL creates a room! */
    assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = false, .version = 0};
    g_cloud.room_create_calls = 0U;
    g_cloud.room_assignment_calls = 0U;
    xiaotai_ui_request_t req_room_create = make_req(XIAOTAI_UI_ROOM_JOIN, 0U);
    assert(xiaotai_ui_post(&req_room_create) == XIAOTAI_OK);
    settle();
    assert(g_cloud.room_create_calls == 1U && snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    leave_r = make_req(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(xiaotai_ui_post(&leave_r) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);

    /* 8. FACTORY_RESET(26): error recovery restores bit 26; success during active call tears down
     * call, clears bits 25/26/new-sessions (idempotent), and async failure notification restores bit 26. */
    fix.reset_err = XIAOTAI_ERR_NO_MEM;
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    settle();
    assert(atomic_load(&fix.reset_calls) == 1U);
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U);

    xiaotai_cloud_service_call_signal inc2 = inc;
    inc2.online_generation = 2U;
    assert(xiaotai_live_feed_call_signal(&inc2) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    fix.reset_err = XIAOTAI_OK;
    fix.pause_reset = true;
    fix.observed_snap_ok = fix.observed_reprov_bit_clear = fix.observed_reset_bit_clear = false;
    ASSERT_HOST(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    /* The reject worker marks itself idle before posting the final drain.
     * Synchronize with the hook itself, then let the owner finish dispatch. */
    ASSERT_HOST(xiaotai_signal_take(&fix.entered, 2000U));
    xiaotai_signal_give(&fix.release);
    settle();
    ASSERT_HOST(atomic_load(&fix.reset_calls) == 2U);
    assert(fix.observed_snap_ok && fix.observed_reprov_bit_clear && fix.observed_reset_bit_clear &&
           fix.observed_no_activity);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_REPROVISION)) == 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) == 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) == 0U);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_ERR_INVALID_STATE);

    xiaotai_live_notify_system_reset_failed();
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U);

    /* 9. P1-3: Queueing AI_START or VIEW_OPEN right behind FACTORY_RESET(26) before owner
     * drains MUST reject both and never start a session during system_resetting! */
    boot_env(300U, 300U);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    fix.reprov_err = XIAOTAI_OK;
    fix.reset_err = XIAOTAI_OK;
    fix.pause_reprov = false;
    fix.pause_reset = false;
    xiaotai_live_set_system_hooks(&sys_hooks);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    assert(xiaotai_ui_post(&ai_start) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    boot_env(300U, 300U);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    xiaotai_live_set_system_hooks(&sys_hooks);
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    xiaotai_ui_request_t view_open = make_req(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    assert(xiaotai_ui_post(&view_open) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);

    /* 10. Operation barrier: concurrent xiaotai_live_reset() while reprovision or factory_reset
     * hook is in flight MUST wait until callback exits (zero UAF / zero deadlock). */
    boot_env(300U, 300U);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    xiaotai_live_set_system_hooks(&sys_hooks);
    fix.pause_reprov = true;
    xiaotai_signal_t reset_done;
    assert(xiaotai_signal_init(&reset_done) == XIAOTAI_OK);
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&fix.entered, 2000U));
    xiaotai_task_t rtask;
    const xiaotai_task_config_t rcfg = {
        .name = "test_reset_25",
        .entry = concurrent_live_reset_task,
        .arg = &reset_done,
        .stack_bytes = 8192U,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&rcfg, &rtask) == XIAOTAI_OK);
    /* Reset MUST wait while callback is inside enter_operation() barrier. */
    assert(!xiaotai_signal_take(&reset_done, 40U));
    xiaotai_signal_give(&fix.release);
    assert(xiaotai_signal_take(&reset_done, 2000U));
    xiaotai_signal_deinit(&reset_done);
    xiaotai_signal_deinit(&fix.entered);
    xiaotai_signal_deinit(&fix.release);

    puts("  [pass] issue_313_actions_25_26_27_full");
}

typedef struct {
    const char *name;
    uint32_t mask;
    int64_t timeout_us;
    xiaotai_err_t err;
    xiaotai_lease_key_t key;
    xiaotai_lease_snapshot_t snap;
} lease_probe_ctx_t;

static void lease_probe_request_owner(void *ctx)
{
    lease_probe_ctx_t *p = (lease_probe_ctx_t *)ctx;
    const xiaotai_lease_request_t req = {
        .name = p->name,
        .generation = 9999U,
        .resources = p->mask,
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + p->timeout_us,
    };
    p->err = xiaotai_lease_request(&req, &p->key);
    if (p->err == XIAOTAI_OK) (void)xiaotai_lease_snapshot(p->key, &p->snap);
}

static void lease_probe_snap_owner(void *ctx)
{
    lease_probe_ctx_t *p = (lease_probe_ctx_t *)ctx;
    p->err = xiaotai_lease_snapshot(p->key, &p->snap);
}

static void lease_probe_return_owner(void *ctx)
{
    lease_probe_ctx_t *p = (lease_probe_ctx_t *)ctx;
    p->err = xiaotai_lease_confirm_return(p->key, p->mask);
}

static void lease_probe_advance_owner(void *ctx)
{
    const int64_t delta_us = *(const int64_t *)ctx;
    xiaotai_os_host_advance_us(delta_us);
}

static void test_b2_2_resource_lease_arbitration(void)
{
    /* 1. Active live_view MUST hold a resource_lease (NOT legacy xiaotai_activity)
     *    and external higher-priority xiaotai_lease_request MUST trigger async 5-step
     *    teardown + explicit confirm_return before granting! */
    boot_env(500U, 500U);
    assert(xiaotai_lease_idle());
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(!xiaotai_lease_idle());
    assert(!xiaotai_activity_active());

    /* Equal/lower priority request must fail BUSY without disturbing view. */
    lease_probe_ctx_t low = {.name = "view", .mask = XIAOTAI_RESOURCE_LINK, .timeout_us = 3000000LL};
    assert(xiaotai_run(lease_probe_request_owner, &low) == XIAOTAI_OK);
    settle();
    assert(low.err == XIAOTAI_ERR_BUSY);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    /* Higher-priority request ("ai") preempts view asynchronously via resource_lease.h! */
    lease_probe_ctx_t high = {
        .name = "ai",
        .mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK,
        .timeout_us = 3000000LL,
    };
    assert(xiaotai_run(lease_probe_request_owner, &high) == XIAOTAI_OK);
    settle();
    assert(high.err == XIAOTAI_OK);
    assert(high.snap.pending == high.mask && high.snap.held == 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_sub_audio_calls == 2U && !g_cloud.last_sub_audio_on);
    assert(g_asm.pump_stops == 1U && g_media.stop_calls == 1U && g_cloud.rtc_idle_calls == 1U);

    assert(xiaotai_run(lease_probe_snap_owner, &high) == XIAOTAI_OK);
    settle();
    assert(high.err == XIAOTAI_OK && high.snap.held == high.mask && high.snap.pending == 0U);
    assert(xiaotai_run(lease_probe_return_owner, &high) == XIAOTAI_OK);
    settle();
    assert(high.err == XIAOTAI_OK && xiaotai_lease_idle());

    /* 2. 3-second timeout isolation: if view RTC_IDLE stays BUSY across the 3s handoff
     *    deadline, framework reclaims view's bits into recovering (blocking new grants),
     *    waiter times out, and once RTC_IDLE succeeds view confirms recovery -> idle! */
    boot_env(500U, 500U);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;

    lease_probe_ctx_t waiter = {
        .name = "call",
        .mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK,
        .timeout_us = 3000000LL,
    };
    assert(xiaotai_run(lease_probe_request_owner, &waiter) == XIAOTAI_OK);
    settle();
    assert(waiter.err == XIAOTAI_OK && waiter.snap.pending == waiter.mask);

    /* Advance monotonic clock past 3s while RTC_IDLE is still BUSY. */
    int64_t advance = 3100000LL;
    assert(xiaotai_run(lease_probe_advance_owner, &advance) == XIAOTAI_OK);
    settle();

    /* Waiter key is retired (TIMED_OUT); resources are isolated in recovering (BUSY)! */
    assert(xiaotai_run(lease_probe_snap_owner, &waiter) == XIAOTAI_OK);
    settle();
    assert(waiter.err == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_lease_idle());
    lease_probe_ctx_t blocked = {
        .name = "call",
        .mask = XIAOTAI_RESOURCE_LINK,
        .timeout_us = 3000000LL,
    };
    assert(xiaotai_run(lease_probe_request_owner, &blocked) == XIAOTAI_OK);
    settle();
    assert(blocked.err == XIAOTAI_ERR_BUSY);

    /* Unblock RTC_IDLE -> view drain completes and confirms recovery -> idle! */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const int64_t dl = xiaotai_time_us() + 1500000LL;
    while (!xiaotai_lease_idle() && xiaotai_time_us() < dl) xiaotai_delay_ms(10U);
    settle();
    assert(xiaotai_lease_idle());
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);

    /* 3. Reset with active + reclaimed/draining leases releases everything cleanly (zero leak). */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE && !xiaotai_lease_idle());
    xiaotai_live_reset();
    settle();
    assert(xiaotai_lease_idle());
    puts("  [pass] b2_2_resource_lease_arbitration");
}

#include "live_busy_fixture.h"

/* Only the worker sees a full FIFO. Reset and hangup must cancel its
 * outstanding call-info delivery well before the answer timer expires. */
static void test_cancel_info_post(bool reset)
{
    busy_boot();
    assert(!xiaotai_signal_init(&info_posted));
    atomic_store(&block_info_post, true);
    busy_begin(BUSY_CALL);
    assert(xiaotai_signal_take(&info_posted, 1000));
    const int64_t start = xiaotai_time_us();
    if (reset) xiaotai_live_reset();
    else busy_end_by_user(BUSY_CALL);
    assert(!xiaotai_live_wait_workers_idle(500));
    assert(xiaotai_time_us() - start < 1000000);
    atomic_store(&block_info_post, false);
    xiaotai_signal_deinit(&info_posted);
    assert(xiaotai_lease_idle());
}

static bool busy_wait(enum busy_flow flow, bool up, uint32_t ms)
{
    const int64_t deadline = xiaotai_time_us() + (int64_t)ms * 1000;
    do {
        const xiaotai_ui_snapshot_t s = snap_now();
        const uint8_t state = flow == BUSY_AI ? s.ai.state : flow == BUSY_ROOM ? s.room.state : s.call.state;
        const uint8_t want = flow == BUSY_CALL ? (up ? XIAOTAI_UI_CALL_TALKING : XIAOTAI_UI_CALL_IDLE)
                                               : (up ? XIAOTAI_UI_SESSION_ACTIVE : XIAOTAI_UI_SESSION_IDLE);
        if (state == want) return true;
        xiaotai_delay_ms(5U);
    } while (xiaotai_time_us() < deadline);
    return false;
}

static void busy_wait_hits(unsigned want)
{
    for (unsigned i = 0U; i < 400U && atomic_load(&busy_hits) < want; ++i) xiaotai_delay_ms(5U);
    assert(atomic_load(&busy_hits) >= want);
}

static void test_busy_dial_and_commands(void)
{
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    for (unsigned i = 0; i < 2; ++i) {
        busy_boot();
        assert(!xiaotai_live_set_contacts(&peer, 1U));
        settle();
        busy_arm(i ? BUSY_RTC_START : BUSY_ACCESS, 2U, XIAOTAI_OK);
        busy_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        assert(wait_until(dial_completed, 1000U));
        settle();
        assert(call_dialing() && g_cloud.rtc_start_calls == 1U && busy_hits == 2U);
        assert(dial_attempts == (i ? 1U : 3U));
        view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    }

    /* A platform failure is final, even when the same entry point can return BUSY. */
    busy_boot();
    assert(!xiaotai_live_set_contacts(&peer, 1U));
    settle();
    busy_arm(BUSY_ACCESS, 0U, XIAOTAI_FAIL);
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(call_idle() && snap_now().call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
    assert(dial_attempts == 1U && !g_cloud.rtc_start_calls);

    busy_boot();
    assert(!xiaotai_live_set_contacts(&peer, 1U));
    settle();
    busy_arm(BUSY_ACCESS, BUSY_FOREVER, XIAOTAI_OK);
    busy_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    busy_wait_hits(2U);
    busy_end_by_user(BUSY_CALL);
    assert(busy_wait(BUSY_CALL, false, 500U));
    assert(!xiaotai_live_wait_workers_idle(500U));
    assert(!g_cloud.last_dial_peer[0] && !g_cloud.rtc_start_calls);

    busy_boot();
    busy_begin(BUSY_AI);
    assert(busy_wait(BUSY_AI, true, 2000U));
    settle();
    const uint64_t gen = snap_now().ai.generation;
    busy_arm(BUSY_COMMAND, 2U, XIAOTAI_OK);
    view_post(XIAOTAI_UI_AI_SUBMIT, gen);
    assert(busy_hits == 2U && strstr(g_cloud.last_cmd_payload, "submit_speech"));
    caption_piece(g_cloud.last_rtc_gen, "speaking", "happy", false);
    busy_arm(BUSY_COMMAND, 2U, XIAOTAI_OK);
    view_post(XIAOTAI_UI_AI_INTERRUPT, gen);
    assert(busy_hits == 2U && strstr(g_cloud.last_cmd_payload, "interrupt"));
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
}

static void busy_open_room(void)
{
    busy_begin(BUSY_ROOM);
    for (unsigned i = 0U; i < 400U && atomic_load(&busy_step) == BUSY_COMMAND && atomic_load(&busy_left); ++i) {
        xiaotai_delay_ms(5U);
    }
    settle();
    for (unsigned i = 0U; i < 40U && !g_cloud.rtc_cmd_calls; ++i) {
        xiaotai_delay_ms(10U);
        settle();
    }
    join_ack();
}

/* Sends the talk command and reports whether the platform heard it. */
static bool busy_talk_heard(void)
{
    g_cloud.last_cmd_payload[0] = '\0';
    busy_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
    settle();
    return snap_now().ptt && !strcmp(g_cloud.last_cmd_payload, "set_mic_state speaking");
}

/* The platform says BUSY only after the test lets it. */
static xiaotai_err_t busy_late_mic(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_rtc_request *q)
{
    if (q->action != XIAOTAI_CLOUD_SERVICE_RTC_SET_MIC || atomic_load(&busy_step) != BUSY_COMMAND)
        return fc_rtc_send(s, q);
    xiaotai_signal_give(&view_entered);
    assert(xiaotai_signal_take(&view_resume, 5000U));
    return XIAOTAI_ERR_BUSY;
}

/* Answering, starting AI and joining a room all wait the refresh out. */
static void test_busy_platform_only_delays(void)
{
    static const struct { enum busy_flow flow; enum busy_step step; } cases[] = {
        {BUSY_AI, BUSY_ACCESS}, {BUSY_AI, BUSY_ROLE}, {BUSY_AI, BUSY_RTC_START}, {BUSY_AI, BUSY_CONNECT},
        {BUSY_AI, BUSY_SUBSCRIBE}, {BUSY_AI, BUSY_COMMAND}, {BUSY_AI, BUSY_PUMP},
        {BUSY_CALL, BUSY_ACCESS}, {BUSY_CALL, BUSY_RTC_START}, {BUSY_CALL, BUSY_CONNECT},
        {BUSY_CALL, BUSY_SUBSCRIBE}, {BUSY_CALL, BUSY_COMMAND}, {BUSY_CALL, BUSY_PUMP},
        {BUSY_ROOM, BUSY_CONNECT}, {BUSY_ROOM, BUSY_COMMAND},
    };
    for (unsigned i = 0U; i < sizeof cases / sizeof *cases; ++i) {
        const enum busy_flow flow = cases[i].flow;
        printf("  busy flow=%u step=%u\n", (unsigned)flow, (unsigned)cases[i].step);
        fflush(stdout);
        busy_boot();
        busy_arm(cases[i].step, 2U, XIAOTAI_OK);
        if (flow == BUSY_ROOM) busy_open_room();
        else busy_begin(flow);
        assert(busy_wait(flow, true, 2000U));
        settle();
        assert(atomic_load(&busy_hits) == 2U && snap_now().last_failures == 0U);
        if (flow == BUSY_CALL) assert(atomic_load(&busy_infos) == 1U); /* one access is enough */
        if (flow == BUSY_AI) assert(strstr(g_cloud.cmd_history[0], "role-default"));
        busy_end_by_user(flow);
        assert(busy_wait(flow, false, 1000U));
        settle();
        assert(xiaotai_lease_idle());
    }
    puts("  [pass] busy_platform_only_delays");
}

/* Nobody waits any longer once the session is over, and a user's own stop is not a failure. */
static void test_busy_wait_stops_with_session(void)
{
    static const struct { enum busy_flow flow; enum busy_step step; enum busy_end end; } cases[] = {
        {BUSY_AI, BUSY_ACCESS, BUSY_END_USER}, {BUSY_AI, BUSY_RTC_START, BUSY_END_USER},
        {BUSY_AI, BUSY_CONNECT, BUSY_END_USER}, {BUSY_AI, BUSY_PUMP, BUSY_END_USER},
        {BUSY_CALL, BUSY_ACCESS, BUSY_END_USER}, {BUSY_CALL, BUSY_SUBSCRIBE, BUSY_END_USER},
        {BUSY_ROOM, BUSY_COMMAND, BUSY_END_USER},
        {BUSY_AI, BUSY_ACCESS, BUSY_END_OFFLINE}, {BUSY_AI, BUSY_PUMP, BUSY_END_OFFLINE},
        {BUSY_CALL, BUSY_ACCESS, BUSY_END_OFFLINE}, {BUSY_CALL, BUSY_SUBSCRIBE, BUSY_END_OFFLINE},
        {BUSY_ROOM, BUSY_COMMAND, BUSY_END_OFFLINE},
        {BUSY_AI, BUSY_ACCESS, BUSY_END_NEW_ONLINE}, {BUSY_CALL, BUSY_ACCESS, BUSY_END_NEW_ONLINE},
        {BUSY_AI, BUSY_ACCESS, BUSY_END_RESET}, {BUSY_AI, BUSY_CONNECT, BUSY_END_RESET},
        {BUSY_CALL, BUSY_ACCESS, BUSY_END_RESET}, {BUSY_ROOM, BUSY_COMMAND, BUSY_END_RESET},
    };
    for (unsigned i = 0U; i < sizeof cases / sizeof *cases; ++i) {
        const enum busy_flow flow = cases[i].flow;
        const enum busy_end end = cases[i].end;
        printf("  busy flow=%u step=%u end=%u\n", (unsigned)flow, (unsigned)cases[i].step, (unsigned)end);
        fflush(stdout);
        busy_boot();
        if (flow == BUSY_ROOM) {
            busy_open_room();
            busy_arm(cases[i].step, BUSY_FOREVER, XIAOTAI_OK);
            busy_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
        } else {
            busy_arm(cases[i].step, BUSY_FOREVER, XIAOTAI_OK);
            busy_begin(flow);
        }
        busy_wait_hits(2U);
        const int64_t from = xiaotai_time_us();
        if (end == BUSY_END_USER) busy_end_by_user(flow);
        else if (end == BUSY_END_OFFLINE) assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
        else if (end == BUSY_END_NEW_ONLINE) assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
        else xiaotai_live_reset();
        if (end == BUSY_END_RESET) {
            assert(xiaotai_time_us() - from < 1000000LL);
        } else {
            assert(busy_wait(flow, false, end == BUSY_END_USER ? 300U : 1000U));
            settle();
            const xiaotai_ui_snapshot_t s = snap_now();
            const bool failed = end != BUSY_END_USER;
            if (flow == BUSY_CALL) {
                assert(s.call.end_reason == (failed ? XIAOTAI_UI_CLOUD_FAILED : XIAOTAI_UI_LOCAL_HANGUP));
            } else {
                assert(s.last_failures == (failed ? 1U : 0U));
            }
        }
        const unsigned hits = atomic_load(&busy_hits);
        xiaotai_delay_ms(LIVE_RTC_DRAIN_RETRY_MS + 20U);
        assert(atomic_load(&busy_hits) == hits);
        if (end != BUSY_END_RESET) assert(xiaotai_lease_idle());
    }
    puts("  [pass] busy_wait_stops_with_session");
}

/* The wait has an end, and any other error still fails at its first answer. */
static void test_busy_wait_limit_and_other_errors(void)
{
    static const struct { enum busy_flow flow; enum busy_step step; } cases[] = {
        {BUSY_AI, BUSY_ACCESS}, {BUSY_AI, BUSY_PUMP}, {BUSY_CALL, BUSY_ACCESS}, {BUSY_CALL, BUSY_SUBSCRIBE},
        {BUSY_ROOM, BUSY_COMMAND},
    };
    for (unsigned i = 0U; i < 2U * (sizeof cases / sizeof *cases); ++i) {
        const enum busy_flow flow = cases[i / 2U].flow;
        const enum busy_step step = cases[i / 2U].step;
        const bool limit = i % 2U == 0U;
        printf("  busy flow=%u step=%u limit=%d\n", (unsigned)flow, (unsigned)step, limit);
        fflush(stdout);
        busy_boot();
        if (flow == BUSY_ROOM) busy_open_room();
        live_lock_acquire();
        g_live.busy_wait_ms = limit ? 100U : 0U;
        live_lock_release();
        busy_arm(step, limit ? BUSY_FOREVER : 1U, XIAOTAI_FAIL);
        if (flow == BUSY_ROOM) busy_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
        else busy_begin(flow);
        assert(busy_wait(flow, false, 1000U));
        settle();
        const xiaotai_ui_snapshot_t s = snap_now();
        if (flow != BUSY_CALL) assert(s.last_failures == 1U);
        else assert(s.call.end_reason == (step == BUSY_PUMP ? XIAOTAI_UI_MEDIA_FAILED : XIAOTAI_UI_CLOUD_FAILED));
        assert(limit ? atomic_load(&busy_hits) >= 2U : atomic_load(&busy_hits) == 1U);
        busy_arm(BUSY_NONE, 0U, XIAOTAI_OK);
        settle();
        assert(xiaotai_lease_idle());
    }
    puts("  [pass] busy_wait_limit_and_other_errors");
}

/* Pressing the talk key over and over while the platform is busy keeps the room,
 * and the server ends up with the last key state. */
static void test_busy_talk_key_keeps_room(void)
{
    busy_boot();
    busy_open_room();
    const uint64_t room = snap_now().room.generation;
    for (unsigned last = 0U; last < 2U; ++last) {
        busy_arm(BUSY_COMMAND, BUSY_FOREVER, XIAOTAI_OK);
        for (unsigned i = 0U; i < 3U * LIVE_AI_IO_CAP + last; ++i) {
            busy_post(i % 2U ? XIAOTAI_UI_ROOM_LISTEN : XIAOTAI_UI_ROOM_TALK, room);
        }
        busy_wait_hits(2U);
        busy_arm(BUSY_NONE, 0U, XIAOTAI_OK);
        settle();
        const xiaotai_ui_snapshot_t s = snap_now();
        assert(s.room.state == XIAOTAI_UI_SESSION_ACTIVE && s.room.generation == room && !s.last_failures);
        assert(s.ptt == last && !strcmp(g_cloud.last_cmd_payload,
                                        last ? "set_mic_state speaking" : "set_mic_state off"));
    }
    /* Free again: each press goes out by itself. */
    const unsigned calls = g_cloud.rtc_cmd_calls;
    view_post(XIAOTAI_UI_ROOM_LISTEN, room);
    view_post(XIAOTAI_UI_ROOM_TALK, room);
    assert(g_cloud.rtc_cmd_calls == calls + 2U && strstr(g_cloud.last_cmd_payload, "speaking"));
    view_post(XIAOTAI_UI_ROOM_LEAVE, room);
    puts("  [pass] busy_talk_key_keeps_room");
}

/* A talk command that was waiting when the room ended leaves nothing behind: the
 * talk key works in the next room. */
static void test_busy_talk_key_in_next_room(void)
{
    /* The user leaves while the command waits. */
    busy_boot();
    busy_open_room();
    busy_arm(BUSY_COMMAND, BUSY_FOREVER, XIAOTAI_OK);
    busy_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
    busy_wait_hits(2U);
    busy_end_by_user(BUSY_ROOM);
    assert(busy_wait(BUSY_ROOM, false, 1000U));
    busy_arm(BUSY_NONE, 0U, XIAOTAI_OK);
    settle();
    busy_open_room();
    assert(busy_talk_heard());

    /* The room drops first, and the platform says BUSY only after that. */
    busy_boot();
    live_lock_acquire();
    g_live.cloud_ops.rtc_send = busy_late_mic;
    live_lock_release();
    assert(xiaotai_signal_init(&view_entered) == XIAOTAI_OK && xiaotai_signal_init(&view_resume) == XIAOTAI_OK);
    busy_open_room();
    busy_arm(BUSY_COMMAND, BUSY_FOREVER, XIAOTAI_OK);
    busy_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
    assert(xiaotai_signal_take(&view_entered, 1000U));
    const xiaotai_cloud_service_rtc_event closed = {.generation = g_cloud.last_rtc_gen,
        .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED, .result = XIAOTAI_FAIL};
    assert(xiaotai_live_feed_rtc_event(&closed) == XIAOTAI_OK);
    assert(busy_wait(BUSY_ROOM, false, 1000U));
    busy_arm(BUSY_NONE, 0U, XIAOTAI_OK);
    xiaotai_signal_give(&view_resume);
    settle();
    busy_open_room();
    assert(busy_talk_heard());
    puts("  [pass] busy_talk_key_in_next_room");
}

/* A member change that meets a busy platform is read again without another change. */
static void test_busy_members_are_read_again(void)
{
    busy_boot();
    busy_open_room();
    const uint64_t rtc = g_cloud.last_rtc_gen;
    /* Each round comes after the limit of the one before, and gets a full wait again. */
    for (unsigned round = 0U; round < 2U; ++round) {
        if (round) xiaotai_delay_ms(400U);
        live_lock_acquire();
        g_live.busy_wait_ms = 400U;
        live_view_set_room_members_locked(0U);
        live_lock_release();
        busy_arm(BUSY_MEMBERS, 2U, XIAOTAI_OK);
        feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED, 0, XIAOTAI_OK, NULL);
        assert(atomic_load(&busy_hits) == 1U && snap_now().room_members == 0U);
        for (unsigned i = 0U; i < 200U && snap_now().room_members != 2U; ++i) xiaotai_delay_ms(5U);
        assert(snap_now().room_members == 2U && atomic_load(&busy_hits) == 2U);
    }
    busy_arm(BUSY_MEMBERS, BUSY_FOREVER, XIAOTAI_OK);
    feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED, 0, XIAOTAI_OK, NULL);
    busy_wait_hits(2U);
    busy_end_by_user(BUSY_ROOM);
    assert(busy_wait(BUSY_ROOM, false, 1000U));
    settle();
    const unsigned hits = atomic_load(&busy_hits);
    xiaotai_delay_ms(LIVE_RTC_DRAIN_RETRY_MS + 20U);
    assert(atomic_load(&busy_hits) == hits && xiaotai_lease_idle());
    puts("  [pass] busy_members_are_read_again");
}

static void test_b2_2_memo1_wx_early_answer_business_busy(void)
{
    ai313_setup(false);
    g_cloud.simulate_business_slot = true;
    atomic_store(&g_cloud.business_held, false);
    const uint64_t ai_rtc = ai313_start_active_ai();
    g_ai313_emit_early_wx_answer = true;
    g_ai313_hold_business_on_early_wx = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"memo1-wx\",\"method\":\"device_action\","
                "\"params\":{\"action\":\"call_wechat\",\"arguments\":{\"contact_name\":\"妈妈\",\"call_type\":\"audio\"}}}");
    const int64_t dl = xiaotai_time_us() + 2000000LL;
    while (snap_now().call.state != XIAOTAI_UI_CALL_CONNECTING && xiaotai_time_us() < dl) {
        xiaotai_delay_ms(10U);
    }
    settle();
    assert(g_ai313_wx_calls == 1U);
    assert(g_ai313_wx_cancels == 0U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_ai313_wx_cancels == 0U);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());
    puts("  [pass] b2_2_memo1_wx_early_answer_business_busy");
}

static void memo2_bus_rtc_handler(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_cloud_service_rtc_event)) return;
    xiaotai_cloud_service_rtc_event ev;
    memcpy(&ev, event->data, sizeof(ev));
    (void)xiaotai_live_feed_rtc_event(&ev);
}

static xiaotai_err_t memo2_bus_init(void)
{
    return xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, memo2_bus_rtc_handler, NULL);
}

static void test_b2_2_memo2_bus_backlog_gt80ms_terminal_order(void)
{
    /* Simulate real production bus path (live_start.c:946): terminal RTC_CLOSED is
     * emitted via xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC) while the owner
     * is stalled for >100ms (>80ms drain retry timer). When owner resumes, framework
     * runs timers_run() BEFORE popping the queued bus event; dead AI MUST NOT bounce
     * back to ACTIVE! */
    assert(xiaotai_signal_init(&g_ai313_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_release) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);

    xiaotai_framework_reset();
    xiaotai_live_reset();
    memset(&g_cloud, 0, sizeof g_cloud);
    g_cloud.auto_rtc_connect = true;
    g_cloud.auto_ai_handshake = true;
    memset(&g_media, 0, sizeof g_media);
    g_media.preferred = XIAOTAI_VIDEO_H264;
    g_media.volume = 60U;
    memset(&g_asm, 0, sizeof g_asm);
    g_asm.net.online = true;

    static const xiaotai_priority_t k_priorities[] = {
        {"call", 10}, {"ai", 5}, {"room", 4}, {"view", 3}, {NULL, 0},
    };
    static const xiaotai_module_t live_mod = {.name = "live", .init = reg_module_init};
    static const xiaotai_module_t bus_mod = {.name = "memo2_bus", .init = memo2_bus_init};
    static const xiaotai_module_t *const mods[] = {&live_mod, &bus_mod};
    const xiaotai_framework_config_t fw = {
        .priorities = k_priorities,
        .modules = mods,
        .module_count = 2U,
    };
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.rtc_send_command = ai313_rtc_send_cmd;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)&g_cloud, &ops);
    xiaotai_live_set_media(&k_fake_media_ops);
    const xiaotai_live_assembly_hooks_t hooks = {
        .net_snapshot = fa_net_snapshot,
        .pump_start = fa_pump_start,
        .pump_stop = fa_pump_stop,
    };
    xiaotai_live_set_assembly(&hooks);
    assert(xiaotai_live_set_device_id("memo2-dev") == XIAOTAI_OK);
    assert(xiaotai_live_set_resident(true) == XIAOTAI_OK);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    const xiaotai_cloud_service_contact dev = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "dev-living", .name = "客厅",
        .online_known = true, .online = true,
    };
    assert(xiaotai_live_set_contacts(&dev, 1U) == XIAOTAI_OK);
    settle();

    const uint64_t ai_rtc = ai313_start_active_ai();
    g_cloud.rtc_cmd_err = XIAOTAI_FAIL;
    g_ai313_pause_handoff_cmd = true;
    feed_ai(ai_rtc,
                "{\"jsonrpc\":\"2.0\",\"id\":\"memo2-id\",\"method\":\"device_action\","
                "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}");
    assert(xiaotai_signal_take(&g_ai313_entered, 2000U));

    /* Hold owner >110ms (>80ms drain retry timer) while enqueuing terminal RTC_CLOSED on real bus. */
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    const xiaotai_cloud_service_rtc_event closed_bus = {
        .generation = ai_rtc,
        .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
        .result = XIAOTAI_FAIL,
    };
    assert(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, NULL, &closed_bus, sizeof(closed_bus)) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_release);
    xiaotai_delay_ms(120U);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    g_cloud.rtc_cmd_err = XIAOTAI_OK;

    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(xiaotai_lease_idle());

    xiaotai_signal_deinit(&g_ai313_entered);
    xiaotai_signal_deinit(&g_ai313_release);
    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    puts("  [pass] b2_2_memo2_bus_backlog_gt80ms_terminal_order");
}

static void test_b2_2_memo3_room_closed_or_cancel_during_token_window(void)
{
    assert(xiaotai_signal_init(&g_ai313_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_release) == XIAOTAI_OK);

    for (unsigned mode = 0U; mode < 2U; ++mode) {
        ai313_setup(false);
        g_cloud.assigned_room = (xiaotai_cloud_service_room){.assigned = true, .version = 50U + mode};
        snprintf(g_cloud.assigned_room.id, sizeof g_cloud.assigned_room.id, "room-token-win");
        snprintf(g_cloud.assigned_room.code, sizeof g_cloud.assigned_room.code, "631578");
        const uint64_t ai_rtc = ai313_start_active_ai();
        const unsigned rtc_starts_before = g_cloud.rtc_start_calls;

        g_ai313_pause_room_connect = true;
        feed_ai(ai_rtc,
                    "{\"jsonrpc\":\"2.0\",\"id\":\"memo3-rm\",\"method\":\"device_action\","
                    "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}");
        assert(xiaotai_signal_take(&g_ai313_entered, 2000U));
        assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);

        if (mode == 0U) {
            /* Deliver ROOM_CLOSED during token fetch with SAME assignment_version! */
            xiaotai_cloud_service_room_signal rsig = {
                .online_generation = 1U,
                .assignment_version = 50U + mode,
                .kind = XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED,
            };
            snprintf(rsig.room_id, sizeof rsig.room_id, "room-token-win");
            assert(xiaotai_run(room_job, &rsig) == XIAOTAI_OK);
            owner_ping_only();
        } else {
            /* Deliver ROOM_CANCEL during token fetch! */
            const xiaotai_cloud_service_call_signal csig = {
                .online_generation = 1U,
                .kind = XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL,
                .room_id = "room-token-win",
            };
            assert(xiaotai_live_feed_call_signal(&csig) == XIAOTAI_OK);
            owner_ping_only();
        }

        /* Now let late room_connect (token) return OK! */
        xiaotai_signal_give(&g_ai313_release);
        settle();

        assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
        assert(g_live.room.active.id[0] == '\0');
        assert(g_cloud.rtc_start_calls == rtc_starts_before);
        assert(xiaotai_lease_idle());
    }

    xiaotai_signal_deinit(&g_ai313_entered);
    xiaotai_signal_deinit(&g_ai313_release);
    puts("  [pass] b2_2_memo3_room_closed_or_cancel_during_token_window");
}

static void test_b2_2_memo7_actions25_26_drain_and_late_call_guard(void)
{
    sys_hook_fixture_t fix = {0};
    assert(xiaotai_signal_init(&fix.entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&fix.release) == XIAOTAI_OK);
    const xiaotai_live_system_hooks_t sys_hooks = {
        .reprovision = fake_sys_reprovision,
        .factory_reset = fake_sys_factory_reset,
        .ctx = &fix,
    };

    /* 7a: Action 25 (REPROVISION) while live_view is active with slow async unsub_14
     *     MUST wait for unsub_14 -> pump_stop -> media_stop -> rtc_idle -> confirm_return
     *     convergence BEFORE invoking reprovision hook! */
    boot_env(500U, 500U);
    assert(xiaotai_signal_init(&g_cloud.sub_audio_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.sub_audio_release) == XIAOTAI_OK);
    g_cloud.sub_audio_sigs_ready = true;
    xiaotai_live_set_system_hooks(&sys_hooks);

    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    vt_reset();
    g_cloud.block_sub_audio = true;
    const xiaotai_ui_request_t req_reprov = make_req(XIAOTAI_UI_REPROVISION, 0U);
    assert(xiaotai_ui_post(&req_reprov) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 2000U));
    xiaotai_delay_ms(40U);
    /* Hook MUST NOT have fired while unsub_14 is still in flight, and lease MUST NOT be early-returned! */
    assert(atomic_load(&fix.reprov_calls) == 0U);
    assert(!xiaotai_lease_idle());

    g_cloud.block_sub_audio = false;
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    const int64_t dl7a = xiaotai_time_us() + 2000000LL;
    while (atomic_load(&fix.reprov_calls) == 0U && xiaotai_time_us() < dl7a) xiaotai_delay_ms(5U);
    settle();
    assert(atomic_load(&fix.reprov_calls) == 1U);
    assert(fix.observed_no_activity);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(true, true, true, false);

    /* 7b: Action 26 (FACTORY_RESET) while live_view is ALREADY closing (view_closing == true)
     *     MUST NOT prematurely release view lease and MUST wait for full 5-step convergence! */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    vt_reset();
    g_cloud.block_sub_audio = true;
    const xiaotai_ui_request_t req_close = make_req(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(xiaotai_ui_post(&req_close) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 2000U));

    const xiaotai_ui_request_t req_reset = make_req(XIAOTAI_UI_FACTORY_RESET, 0U);
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    xiaotai_delay_ms(40U);
    assert(atomic_load(&fix.reset_calls) == 0U);
    assert(!xiaotai_lease_idle());

    /* 7c: Late CALL_INCOMING and VOIP_INCOMING during draining / system_resetting MUST be
     *     rejected and NEVER enter RINGING! */
    const xiaotai_cloud_service_call_signal late_dev = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "late-dev-room",
        .caller_id = "late-peer",
    };
    const unsigned rej_before = g_cloud.call_reject_calls;
    assert(xiaotai_live_feed_call_signal(&late_dev) == XIAOTAI_OK);
    xiaotai_delay_ms(20U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.call_reject_calls == rej_before + 1U);

    g_cloud.block_sub_audio = false;
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    const int64_t dl7b = xiaotai_time_us() + 2000000LL;
    while (atomic_load(&fix.reset_calls) == 0U && xiaotai_time_us() < dl7b) xiaotai_delay_ms(5U);
    settle();
    assert(atomic_load(&fix.reset_calls) == 1U);
    assert(fix.observed_no_activity);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(true, true, true, false);

    /* Late CALL_INCOMING after system_resetting is set MUST still be rejected! */
    assert(xiaotai_live_feed_call_signal(&late_dev) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.call_reject_calls == rej_before + 2U);

    /* Queued ANSWER right behind FACTORY_RESET while RINGING MUST be rejected! */
    xiaotai_signal_deinit(&g_cloud.sub_audio_entered);
    xiaotai_signal_deinit(&g_cloud.sub_audio_release);
    g_cloud.sub_audio_sigs_ready = false;

    boot_env(500U, 500U);
    xiaotai_live_set_system_hooks(&sys_hooks);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);
    assert(xiaotai_live_feed_call_signal(&late_dev) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t ring_gen = snap_now().call.generation;
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    assert(xiaotai_ui_post(&req_reset) == XIAOTAI_OK);
    const xiaotai_ui_request_t queued_ans = make_req(XIAOTAI_UI_ANSWER, ring_gen);
    assert(xiaotai_ui_post(&queued_ans) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(xiaotai_lease_idle());

    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    xiaotai_signal_deinit(&fix.entered);
    xiaotai_signal_deinit(&fix.release);
    puts("  [pass] b2_2_memo7_actions25_26_drain_and_late_call_guard");
}

static void test_b2_2_c2_p0_worker_drain_keeps_fg_lease_and_gates_call_lease(void)
{
    /* P0: Active AI executes LIVE_AI_IO_SEND_CMD on ai_io_worker while holding BUSINESS.
     * Incoming device call ANSWER preempts AI -> AI teardown hits RTC_IDLE BUSY ->
     * sets draining_rtc_gen + fg_lease_draining_rtc_gen and keeps fg_lease held (call_lease
     * stays pending). When ai_io_worker finishes SEND_CMD and calls
     * live_sess_drain_cancelled_rtc_worker():
     *   1) It MUST NOT clear draining_rtc_gen without owner releasing fg_lease (otherwise
     *      fg_lease is reclaimed after 3s and permanently wedged in recovering!).
     *   2) It MUST NOT call xiaotai_live_complete_handover() while call_lease is still
     *      ungranted (and live_session_on_handover_complete MUST reject ungranted handover complete). */
    boot_env(500U, 500U);
    g_cloud.auto_ai_handshake = true;
    g_cloud.simulate_business_slot = true;
    assert(xiaotai_signal_init(&g_cloud.cmd_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.cmd_release) == XIAOTAI_OK);
    g_cloud.cmd_sigs_ready = true;

    view_post(XIAOTAI_UI_AI_START, 0U);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t ai_gen = snap_now().ai.generation;

    /* Trigger LIVE_AI_IO_SEND_CMD (submit_speech) and pause ai_io_worker holding BUSINESS. */
    g_cloud.pause_cmd_substr = "submit_speech";
    const xiaotai_ui_request_t submit_req = make_req(XIAOTAI_UI_AI_SUBMIT, ai_gen);
    assert(xiaotai_ui_post(&submit_req) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.cmd_entered, 2000U));

    /* Incoming device call + ANSWER while ai_io_worker holds BUSINESS. */
    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-c2-p0",
        .caller_id = "peer-c2-p0",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t call_gen = snap_now().call.generation;

    const xiaotai_ui_request_t ans = make_req(XIAOTAI_UI_ANSWER, call_gen);
    assert(xiaotai_ui_post(&ans) == XIAOTAI_OK);
    /* Give owner loop a few pings to process RETURN_REQUESTED and hit BUSY RTC_IDLE. */
    for (unsigned i = 0U; i < 6U; ++i) owner_ping_only();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);
    assert(!xiaotai_lease_idle());

    /* Defense-in-depth: premature xiaotai_live_complete_handover while call_lease is STILL
     * ungranted (fg_lease held for BUSY drain) MUST NOT enter CONNECTING/TALKING! */
    assert(xiaotai_live_complete_handover(call_gen, XIAOTAI_OK) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);

    /* Unblock SEND_CMD -> ai_io_worker runs live_sess_drain_cancelled_rtc_worker().
     * Owner MUST release fg_lease, framework grants call_lease, call reaches TALKING,
     * and after HANGUP all leases MUST be 100% idle (NOT wedged in recovering!). */
    xiaotai_signal_give(&g_cloud.cmd_release);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);

    /* Advance past 3s to prove fg_lease was genuinely returned (never reclaimed/wedged!). */
    int64_t advance = 3200000LL;
    assert(xiaotai_run(lease_probe_advance_owner, &advance) == XIAOTAI_OK);
    settle();

    view_post(XIAOTAI_UI_HANGUP, call_gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(xiaotai_lease_idle());

    /* Subsequent session must acquire leases cleanly (not permanently BUSY). */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(xiaotai_lease_idle());

    g_cloud.cmd_sigs_ready = false;
    xiaotai_signal_deinit(&g_cloud.cmd_entered);
    xiaotai_signal_deinit(&g_cloud.cmd_release);
    puts("  [pass] b2_2_c2_p0_worker_drain_keeps_fg_lease_and_gates_call_lease");
}

static void test_b2_2_c2_p1_1_answer_reads_authoritative_returning_snapshot(void)
{
    /* P1-1: Active live_view + incoming call RINGING. Hold owner and queue [AI_START, ANSWER]:
     * owner_drain_queue() runs both in the same owner turn before owner_loop() can dispatch
     * queued XIAOTAI_LEASE_RETURN_REQUESTED:
     *   1) AI_START calls xiaotai_lease_request("ai") -> framework sets view.returning != 0
     *      and queues RETURN_REQUESTED(view) on the lease FIFO.
     *   2) ANSWER immediately cancels ai waiter and calls xiaotai_lease_request("call") ->
     *      returns XIAOTAI_ERR_BUSY while local g_live.fg_lease.returning is STILL false!
     * request_answer_lease_owner MUST query xiaotai_lease_snapshot(fg_key), observe
     * returning != 0, wait for view teardown, and complete ANSWER -> TALKING (NOT
     * HANDOVER_FAILED!). */
    boot_env(500U, 500U);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);

    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-c2-p1-1",
        .caller_id = "peer-c2-p1-1",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t call_gen = snap_now().call.generation;

    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));

    const xiaotai_ui_request_t req_ai = make_req(XIAOTAI_UI_AI_START, 0U);
    const xiaotai_ui_request_t req_ans = make_req(XIAOTAI_UI_ANSWER, call_gen);
    assert(xiaotai_ui_post(&req_ai) == XIAOTAI_OK);
    assert(xiaotai_ui_post(&req_ans) == XIAOTAI_OK);

    xiaotai_signal_give(&g_ai313_owner_release);
    settle();

    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING);

    view_post(XIAOTAI_UI_HANGUP, call_gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());

    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    puts("  [pass] b2_2_c2_p1_1_answer_reads_authoritative_returning_snapshot");
}

static void test_b2_2_c2_p1_2_ai_stop_holds_lease_until_end_and_idle(void)
{
    /* P1-2: AI_STOP with handshake acked enqueues async LIVE_AI_IO_END_AND_STOP.
     * fg_lease MUST remain held (!xiaotai_lease_idle()) while end_session is still
     * in flight AND while RTC_IDLE returns BUSY, and only confirm_return once both
     * LIVE_AI_IO_END_AND_STOP and RTC_IDLE truly complete! */
    boot_env(500U, 500U);
    g_cloud.auto_ai_handshake = true;
    assert(xiaotai_signal_init(&g_cloud.cmd_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.cmd_release) == XIAOTAI_OK);
    g_cloud.cmd_sigs_ready = true;

    view_post(XIAOTAI_UI_AI_START, 0U);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(!xiaotai_lease_idle());
    const uint64_t ai_gen = snap_now().ai.generation;

    atomic_store(&held_audio_gen, 0);
    g_cloud.pause_cmd_substr = "end_session";
    const xiaotai_ui_request_t stop_req = make_req(XIAOTAI_UI_AI_STOP, ai_gen);
    assert(xiaotai_ui_post(&stop_req) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.cmd_entered, 2000U));
    assert(atomic_load(&held_audio_gen) == g_cloud.last_rtc_gen);
    owner_ping_only();

    /* While LIVE_AI_IO_END_AND_STOP is blocked in flight, fg_lease MUST NOT be returned! */
    assert(!xiaotai_lease_idle());

    /* Also keep RTC_IDLE BUSY when end_session finishes: fg_lease MUST stay held! */
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    xiaotai_signal_give(&g_cloud.cmd_release);
    xiaotai_delay_ms(120U);
    owner_ping_only();
    assert(!xiaotai_lease_idle());

    /* Once RTC_IDLE succeeds, owner confirms return and framework becomes idle. */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const int64_t dl = xiaotai_time_us() + 2000000LL;
    while (!xiaotai_lease_idle() && xiaotai_time_us() < dl) xiaotai_delay_ms(10U);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(xiaotai_lease_idle());

    g_cloud.cmd_sigs_ready = false;
    xiaotai_signal_deinit(&g_cloud.cmd_entered);
    xiaotai_signal_deinit(&g_cloud.cmd_release);
    puts("  [pass] b2_2_c2_p1_2_ai_stop_holds_lease_until_end_and_idle");
}

static void test_issue_160_p0_2_default_volume_60(void)
{
    xiaotai_framework_reset();
    xiaotai_live_reset();
    const xiaotai_live_media_ops_t prod_media = xiaotai_live_media_ops_production();
    xiaotai_live_set_media(&prod_media);

    const xiaotai_framework_config_t fw = {0};
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);
    const xiaotai_live_config_t cfg = {
        .version = XIAOTAI_LIVE_CONFIG_VERSION,
        .size = sizeof cfg,
        .ring_timeout_ms = 200U,
        .answer_timeout_ms = 200U,
    };
    assert(xiaotai_live_register(&cfg) == XIAOTAI_OK);

    /* Cold-start snapshot MUST report 60% unmuted (never 0% from zero-init pipeline.c). */
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.volume_percent == 60U && s.muted == 0U);
    unsigned pct = 0U;
    bool muted = true;
    assert(xiaotai_media_get_output(&pct, &muted) == XIAOTAI_MEDIA_OK && pct == 60U && !muted);

    /* Registration enqueues passive-view reconciliation. Let it release the
     * live lock before exercising the nonblocking UI post. */
    settle();
    /* Explicit 0% volume via UI contract MUST still mute output to 0%. */
    xiaotai_ui_request_t set0 = make_req(XIAOTAI_UI_SET_OUTPUT, 0U);
    set0.value = 0U;
    set0.muted = 0U;
    assert(xiaotai_ui_post(&set0) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.volume_percent == 0U && s.muted == 0U);
    assert(xiaotai_media_get_output(&pct, &muted) == XIAOTAI_MEDIA_OK && pct == 0U && !muted);

    /* Restore default 60% so subsequent tests start cleanly. */
    assert(xiaotai_media_set_output(60U, false) == XIAOTAI_MEDIA_OK);
    xiaotai_live_reset();
    xiaotai_framework_reset();
    puts("  [pass] issue_160_p0_2_default_volume_60");
}

static void test_issue_160_p0_3_passive_view_listen(void)
{
    /* 0. Camera-less board: even when BOUND + online, passive RTC_LISTEN MUST NOT start. */
    boot_env(300U, 300U);
    g_cloud.auto_rtc_connect = false;
    g_media.preferred = XIAOTAI_VIDEO_OFF;
    const xiaotai_ui_binding_t bound = {.state = (uint8_t)XIAOTAI_UI_BOUND, .delivery = XIAOTAI_UI_DELIVERY_CONFIRMED};
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 0U && xiaotai_lease_idle());
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && snap_now().view_video == 0U);

    /* 1. Bound + online + camera idle -> auto passive RTC_LISTEN (LINK-only lease,
     *    zero media/camera/mic/speaker open, UI stays IDLE with all actions enabled). */
    boot_env(300U, 300U);
    g_cloud.auto_rtc_connect = false;
    view_resources = 0U;
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);
    const uint64_t passive_gen1 = g_cloud.last_rtc_gen;
    assert(passive_gen1 > 0U);
    assert(view_resources == XIAOTAI_RESOURCE_LINK);
    assert(g_media.prepare_calls == 0U && g_media.start_calls == 0U);
    assert(g_asm.pump_starts == 0U && g_cloud.rtc_sub_audio_calls == 0U);
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.view.state == XIAOTAI_UI_SESSION_IDLE && s.view_video == 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_AI_START)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_CLOSE)) == 0U);

    /* RTC_READY on passive listen keeps UI IDLE and zero hardware opened. */
    const xiaotai_cloud_service_rtc_event ready_ev = {
        .generation = passive_gen1, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&ready_ev) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && g_media.prepare_calls == 0U);

    /* 2. Inbound App/H5 RTC_CONNECTED -> acquires media lease (AUDIO_IN|CAMERA|AUDIO_OUT),
     *    opens camera/mic/speaker + stream-14 downlink talkback -> view ACTIVE;
     *    RTC_ENDED -> strict 5-step teardown -> auto-restores passive RTC_LISTEN! */
    view_resources = 0U;
    vt_reset();
    view_connected(passive_gen1);
    s = snap_now();
    assert(s.view.state == XIAOTAI_UI_SESSION_ACTIVE && s.view_video == 1U);
    assert(view_resources == (XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_AUDIO_OUT));
    assert(g_media.prepare_calls == 1U && g_media.start_calls == 1U && g_asm.pump_starts == 1U);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);

    vt_reset();
    const xiaotai_cloud_service_rtc_event ended_ev = {
        .generation = passive_gen1, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&ended_ev) == XIAOTAI_OK);
    settle();
    /* Strict 5-step teardown order preserved: unsub_14 < pump_stop < media_stop < rtc_idle. */
    assert(vt_first(VT_UNSUB_14) >= 0 && vt_first(VT_PUMP_STOP) > vt_first(VT_UNSUB_14));
    assert(vt_first(VT_MEDIA_STOP) > vt_first(VT_PUMP_STOP));
    assert(vt_first(VT_RTC_IDLE) > vt_first(VT_MEDIA_STOP));
    /* Automatically returned to background passive RTC_LISTEN with UI IDLE & hardware off. */
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && snap_now().view_video == 0U);
    assert(g_cloud.rtc_start_calls == 2U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);
    const uint64_t passive_gen2 = g_cloud.last_rtc_gen;
    assert(passive_gen2 > passive_gen1);
    assert(g_media.prepare_calls == 1U && g_media.start_calls == 1U && g_media.stop_calls == 1U);

    /* 3. Preemption by AI_START (with async BUSY RTC_IDLE drain!) -> waits for RTC_CLOSED ->
     *    AI starts cleanly -> AI_STOP -> auto-restores passive RTC_LISTEN! */
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    g_cloud.auto_rtc_connect = true;
    const xiaotai_ui_request_t ai_start = make_req(XIAOTAI_UI_AI_START, 0U);
    assert(xiaotai_ui_post(&ai_start) == XIAOTAI_OK);
    settle();
    /* Passive listen is draining RTC_IDLE (BUSY); AI must NOT start RTC yet! */
    assert(g_cloud.rtc_idle_calls >= 2U);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const xiaotai_cloud_service_rtc_event closed_ev = {
        .generation = passive_gen2, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&closed_ev) == XIAOTAI_OK);
    settle();
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t ai_gen = snap_now().ai.generation;
    const unsigned rtc_starts_during_ai = g_cloud.rtc_start_calls;

    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_AI_STOP, ai_gen);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_start_calls == rtc_starts_during_ai + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 3b. Preemption by ROOM_JOIN -> room CONNECTING -> ROOM_LEAVE -> restores passive listen. */
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .assigned = true, .version = 101, .id = "room-p03-passive", .code = "612345",
    };
    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_ROOM_JOIN, 0U);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    const unsigned rtc_starts_during_room = g_cloud.rtc_start_calls;
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_start_calls == rtc_starts_during_room + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 3c. Preemption by outgoing DIAL -> call DIALING -> HANGUP -> restores passive listen. */
    const xiaotai_cloud_service_contact dev = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "dev-p03-1", .name = "Dev-P03",
        .online_known = true, .online = true,
    };
    assert(xiaotai_live_set_contacts(&dev, 1U) == XIAOTAI_OK);
    settle();
    xiaotai_ui_request_t dial_req = make_req(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    dial_req.value = 0U;
    assert(xiaotai_ui_post(&dial_req) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
    const unsigned rtc_starts_during_dial = g_cloud.rtc_start_calls;
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.rtc_start_calls == rtc_starts_during_dial + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 3d. Manual VIEW_OPEN promotes passive listen to visible CONNECTING without duplicate rtc_start,
     *     and VIEW_CLOSE tears down and restores passive listen. */
    const unsigned rtc_starts_before_manual_view = g_cloud.rtc_start_calls;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING && snap_now().view_video == 1U);
    assert(g_cloud.rtc_start_calls == rtc_starts_before_manual_view);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && snap_now().view_video == 0U);
    assert(g_cloud.rtc_start_calls == rtc_starts_before_manual_view + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 4. Preemption by incoming call ANSWER -> call TALKING -> HANGUP -> restores passive listen. */
    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-passive-preempt", .caller_id = "peer-passive", .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t call_gen = snap_now().call.generation;
    g_cloud.auto_rtc_connect = true;
    view_post(XIAOTAI_UI_ANSWER, call_gen);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    const unsigned rtc_starts_during_call = g_cloud.rtc_start_calls;

    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_HANGUP, call_gen);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_cloud.rtc_start_calls == rtc_starts_during_call + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 5. Offline -> immediately stops passive listen & frees lease; re-online -> restores! */
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    settle();
    assert(xiaotai_lease_idle());
    const unsigned rtc_starts_offline = g_cloud.rtc_start_calls;
    assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_offline + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* A promoted listener cannot wait for the remote peer to leave after Wi-Fi loss. */
    const uint64_t lost_gen = g_cloud.last_rtc_gen;
    view_connected(lost_gen);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    vt_reset();
    g_asm.net.online = false;
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && !snap_now().view_video);
    assert(xiaotai_lease_idle());
    assert(vt_first(VT_UNSUB_14) >= 0 && vt_first(VT_PUMP_STOP) > vt_first(VT_UNSUB_14));
    assert(vt_first(VT_MEDIA_STOP) > vt_first(VT_PUMP_STOP));
    assert(vt_first(VT_RTC_IDLE) > vt_first(VT_MEDIA_STOP));
    g_asm.net.online = true;
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    assert(xiaotai_live_set_online(true, 3U) == XIAOTAI_OK);
    settle();
    assert(g_cloud.last_rtc_gen > lost_gen);
    view_connected(g_cloud.last_rtc_gen);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    settle();
    assert(xiaotai_lease_idle());
    assert(xiaotai_live_set_online(true, 4U) == XIAOTAI_OK);
    settle();

    /* 6. UNBOUND -> immediately stops passive listen & frees lease; re-BOUND -> restores! */
    const xiaotai_ui_binding_t unbound = {.state = (uint8_t)XIAOTAI_UI_UNBOUND};
    assert(xiaotai_live_set_binding(&unbound) == XIAOTAI_OK);
    settle();
    assert(xiaotai_lease_idle());
    const unsigned rtc_starts_unbound = g_cloud.rtc_start_calls;
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_unbound + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 7. Action 25 (REPROVISION) & Action 26 (FACTORY_RESET) stop passive listen and converge cleanly. */
    sys_hook_fixture_t fix = {0};
    assert(xiaotai_signal_init(&fix.entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&fix.release) == XIAOTAI_OK);
    const xiaotai_live_system_hooks_t sh = {
        .reprovision = fake_sys_reprovision, .factory_reset = fake_sys_factory_reset, .ctx = &fix,
    };
    xiaotai_live_set_system_hooks(&sh);
    view_post(XIAOTAI_UI_REPROVISION, 0U);
    assert(atomic_load(&fix.reprov_calls) == 1U && fix.observed_no_activity);
    /* Reprovision finished & still online+bound -> passive listen restored cleanly. */
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    view_post(XIAOTAI_UI_FACTORY_RESET, 0U);
    assert(atomic_load(&fix.reset_calls) == 1U && fix.observed_no_activity && xiaotai_lease_idle());
    xiaotai_signal_deinit(&fix.entered);
    xiaotai_signal_deinit(&fix.release);

    /* 8. Failure & disconnect bounded backoff (anti-storm): never tight-loops on error! */
    boot_env(300U, 300U);
    g_cloud.auto_rtc_connect = false;
    g_cloud.rtc_start_err = XIAOTAI_FAIL;
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 1U && xiaotai_lease_idle());
    xiaotai_delay_ms(40U);
    settle();
    /* Must NOT tight-loop while waiting for 1s backoff! */
    assert(g_cloud.rtc_start_calls == 1U && xiaotai_lease_idle());
    /* Advance virtual clock past 1s backoff with error cleared -> retries once and succeeds! */
    g_cloud.rtc_start_err = XIAOTAI_OK;
    xiaotai_os_host_advance_us(1100000LL);
    settle();
    assert(g_cloud.rtc_start_calls == 2U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* P1-1(a): Normal exit from an ACTIVE live view (ACTIVE -> RTC_ENDED(XIAOTAI_OK))
     * MUST rebuild passive view listen immediately with 0 backoff and reset retry_count. */
    const unsigned rtc_starts_before_active_exit = g_cloud.rtc_start_calls;
    view_connected(g_cloud.last_rtc_gen);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const xiaotai_cloud_service_rtc_event active_remote_end = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&active_remote_end) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_start_calls == rtc_starts_before_active_exit + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* P1-1(b): Repeated RTC_ENDED(XIAOTAI_OK) while STILL passive (never reached ACTIVE)
     * MUST trigger exponential backoff (1s -> 2s) and NEVER tight-loop at 0 ms! */
    const unsigned rtc_starts_before_passive_ok_drop = g_cloud.rtc_start_calls;
    const xiaotai_cloud_service_rtc_event passive_ok_drop_1 = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&passive_ok_drop_1) == XIAOTAI_OK);
    settle();
    assert(xiaotai_lease_idle());
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop);
    /* Attempt 1 backoff is 1000ms: 500ms must NOT retry; +600ms retries once. */
    xiaotai_os_host_advance_us(500000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop);
    xiaotai_os_host_advance_us(600000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop + 1U &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* P1-1(c): Second consecutive passive drop (RTC_ENDED(XIAOTAI_FAIL)) -> attempt 2 backoff is 2000ms. */
    const xiaotai_cloud_service_rtc_event drop_ev = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_FAIL,
    };
    assert(xiaotai_live_feed_rtc_event(&drop_ev) == XIAOTAI_OK);
    settle();
    assert(xiaotai_lease_idle());
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop + 1U);
    xiaotai_os_host_advance_us(1100000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop + 1U);
    xiaotai_os_host_advance_us(1100000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_passive_ok_drop + 2U &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* P1-1(d): RTC_READY resets the listener backoff. A subsequent drop while the promoted
     * view is still CONNECTING starts a new failure streak (attempt 1 = 1000ms). */
    const xiaotai_cloud_service_rtc_event ready_ev_reset = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&ready_ev_reset) == XIAOTAI_OK);
    settle();
    const uint64_t connecting_gen = g_cloud.last_rtc_gen;
    const unsigned rtc_starts_before_conn_drop = g_cloud.rtc_start_calls;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);
    const xiaotai_cloud_service_rtc_event conn_ok_drop = {
        .generation = connecting_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&conn_ok_drop) == XIAOTAI_OK);
    settle();
    assert(xiaotai_lease_idle());
    assert(g_cloud.rtc_start_calls == rtc_starts_before_conn_drop);
    xiaotai_os_host_advance_us(500000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_conn_drop);
    xiaotai_os_host_advance_us(600000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_conn_drop + 1U &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* P1-1(e): Inbound promotion failing before ACTIVE also keeps escalating (attempt 2 = 2000ms);
     * reaching ACTIVE resets retry_count back to 0 so a subsequent passive drop starts at 1000ms. */
    const unsigned rtc_starts_before_inb_fail = g_cloud.rtc_start_calls;
    g_media.prepare_status = XIAOTAI_MEDIA_IO;
    const xiaotai_cloud_service_rtc_event inb_fail_ev = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&inb_fail_ev) == XIAOTAI_OK);
    settle();
    g_media.prepare_status = XIAOTAI_MEDIA_OK;
    assert(xiaotai_lease_idle());
    assert(g_cloud.rtc_start_calls == rtc_starts_before_inb_fail);
    xiaotai_os_host_advance_us(1100000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_inb_fail);
    xiaotai_os_host_advance_us(1000000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_before_inb_fail + 1U &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);
    view_connected(g_cloud.last_rtc_gen);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const xiaotai_cloud_service_rtc_event active_reset_end = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&active_reset_end) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);
    const unsigned rtc_starts_after_active_reset = g_cloud.rtc_start_calls;
    const xiaotai_cloud_service_rtc_event post_active_drop = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&post_active_drop) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_after_active_reset);
    xiaotai_os_host_advance_us(1100000LL);
    settle();
    assert(g_cloud.rtc_start_calls == rtc_starts_after_active_reset + 1U &&
           g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* 9. xiaotai_live_reset() while passive listen is active (with BUSY drain) cleans up 100%. */
    atomic_store(&g_cloud.idle_seq, 0U);
    g_cloud.busy_once = true;
    xiaotai_live_reset();
    assert(xiaotai_lease_idle());
    xiaotai_framework_reset();
    puts("  [pass] issue_160_p0_3_passive_view_listen");
}

static void p0_1_enter_op_job(void *ctx)
{
    (void)ctx;
    assert(live_sess_enter_operation());
}

static void p0_1_leave_op_job(void *ctx)
{
    (void)ctx;
    live_sess_leave_operation();
}

static void p1_1_preempt_media_lease_only_job(void *ctx)
{
    (void)ctx;
    /* Request AUDIO_IN|AUDIO_OUT only (disjoint from fg_lease's LINK) with room priority (4 > view 3)
     * so framework marks view_media_lease.returning != 0 while fg_lease.returning stays 0,
     * then immediately cancel so only view_media_lease remains in returning state. */
    const xiaotai_lease_request_t req = {
        .name = "room",
        .generation = 9001U,
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT,
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + 2000000LL,
    };
    xiaotai_lease_key_t key = {0};
    assert(xiaotai_lease_request(&req, &key) == XIAOTAI_OK);
    assert(xiaotai_lease_cancel(key) == XIAOTAI_OK);
}

static void test_issue_160_r2_p0_1_and_p2_1_passive_reconcile(void)
{
    /* Part A (P0-1): High-priority owner preempting ai_io_worker between post_view_io_done()
     * and wire_depth/view_depth decrement MUST NOT permanently drop passive RTC_LISTEN! */
    boot_env(300U, 300U);
    g_cloud.auto_rtc_connect = false;
    const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 1U};
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 1U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    const uint64_t passive_gen = g_cloud.last_rtc_gen;
    const xiaotai_cloud_service_rtc_event conn_ev = {
        .generation = passive_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&conn_ev) == XIAOTAI_OK);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    const unsigned starts_before = g_cloud.rtc_start_calls;
    /* Hold ai_io_worker inside __wrap_xiaotai_run AFTER enqueueing view_io_done_job so
     * owner finishes teardown + lease release + reconcile while worker still has view_depth == 1! */
    atomic_store(&s_delay_worker_run_ms, 80U);
    const xiaotai_cloud_service_rtc_event end_ev = {
        .generation = passive_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&end_ev) == XIAOTAI_OK);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    atomic_store(&s_delay_worker_run_ms, 0U);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_start_calls == starts_before + 1U);
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* Part B (P2-1): Coalesced offline + online_gen change resets stale 30s backoff immediately. */
    boot_env(300U, 300U);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);
    g_cloud.auto_rtc_connect = false;
    g_cloud.rtc_start_err = XIAOTAI_FAIL;
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 1U);
    /* Drive exponential backoff to 30s cap (1s, 2s, 4s, 8s, 16s -> 30s). */
    const int64_t steps_us[5] = {1100000LL, 2100000LL, 4100000LL, 8100000LL, 16100000LL};
    for (size_t i = 0U; i < 5U; ++i) {
        xiaotai_os_host_advance_us(steps_us[i]);
        settle();
    }
    assert(g_cloud.rtc_start_calls == 6U);

    /* Hold owner while coalescing offline(0) + online(2) with error cleared. */
    g_cloud.rtc_start_err = XIAOTAI_OK;
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    /* Must start passive RTC_LISTEN immediately on online_gen=2 (NOT stuck for 30s)! */
    assert(g_cloud.rtc_start_calls == 7U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    /* Part C (P0-1 timer path): backoff timer firing while view_depth > 0 is not swallowed. */
    g_cloud.rtc_start_err = XIAOTAI_FAIL;
    const xiaotai_cloud_service_rtc_event drop2 = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_FAIL,
    };
    assert(xiaotai_live_feed_rtc_event(&drop2) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 7U && xiaotai_lease_idle());
    /* Hold view_depth == 1 across owner turns so on_passive_view_retry_timeout ACTUALLY fires
     * while view_depth == 1, then release view_depth and verify retry is NOT swallowed! */
    g_cloud.rtc_start_err = XIAOTAI_OK;
    assert(xiaotai_run(p0_1_enter_op_job, NULL) == XIAOTAI_OK);
    settle();
    xiaotai_os_host_advance_us(1100000LL);
    settle();
    /* Deferred while view_depth == 1 */
    assert(g_cloud.rtc_start_calls == 7U);
    assert(xiaotai_run(p0_1_leave_op_job, NULL) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 8U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    xiaotai_live_reset();
    xiaotai_framework_reset();
    puts("  [pass] issue_160_r2_p0_1_and_p2_1_passive_reconcile");
}

static void test_issue_160_r2_p1_1_answer_busy_view_media_lease(void)
{
    /* P1-1: Inbound passive view holds fg_lease (LINK) + view_media_lease (AUDIO_IN|CAMERA|AUDIO_OUT).
     * When only view_media_lease is marked returning in the framework (while fg_lease.returning == 0
     * and local view_media_lease.returning is still false before RETURN_REQUESTED dispatch),
     * incoming ANSWER hits XIAOTAI_ERR_BUSY on xiaotai_lease_request("call").
     * request_answer_lease_owner MUST inspect view_media_lease's authoritative snapshot, wait for
     * view teardown + media lease return, and complete ANSWER -> TALKING (NOT HANDOVER_FAILED!). */
    boot_env(500U, 500U);
    assert(xiaotai_signal_init(&g_ai313_owner_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_ai313_owner_release) == XIAOTAI_OK);
    g_cloud.auto_rtc_connect = false;
    const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 1U};
    assert(xiaotai_live_set_binding(&bound) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_start_calls == 1U && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    const uint64_t passive_gen = g_cloud.last_rtc_gen;
    const xiaotai_cloud_service_rtc_event conn_ev = {
        .generation = passive_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&conn_ev) == XIAOTAI_OK);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    const xiaotai_cloud_service_call_signal inc = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-r2-p1-1",
        .caller_id = "peer-r2-p1-1",
        .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&inc) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t call_gen = snap_now().call.generation;

    g_cloud.auto_rtc_connect = true;
    assert(xiaotai_run(ai313_hold_owner_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 2000U));

    /* Same owner turn: preempt view_media_lease ONLY (fg_lease stays non-returning), then ANSWER! */
    assert(xiaotai_run(p1_1_preempt_media_lease_only_job, NULL) == XIAOTAI_OK);
    const xiaotai_ui_request_t req_ans = make_req(XIAOTAI_UI_ANSWER, call_gen);
    assert(xiaotai_ui_post(&req_ans) == XIAOTAI_OK);

    xiaotai_signal_give(&g_ai313_owner_release);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();

    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING);

    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_HANGUP, call_gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    /* Passive listen also automatically restored after hangup! */
    assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
    xiaotai_live_reset();
    xiaotai_framework_reset();
    puts("  [pass] issue_160_r2_p1_1_answer_busy_view_media_lease");
}
