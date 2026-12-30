// SPDX-License-Identifier: MIT
/* Uses the live business harness with real owner, worker and lease arbitration. */
#undef NDEBUG
#include <assert.h>

static xiaotai_ui_request_t dial_request(uint8_t action, uint16_t index)
{
    xiaotai_ui_request_t req = make_req(action, snap_now().contacts_generation);
    req.value = index;
    return req;
}

static void check_ai_unchanged(xiaotai_ui_snapshot_t before)
{
    settle();
    const xiaotai_ui_snapshot_t now = snap_now();
    assert(now.ai.state == XIAOTAI_UI_SESSION_ACTIVE && now.ai.generation == before.ai.generation);
    assert(now.ai_start_error == XIAOTAI_UI_AI_START_ERROR_NONE && now.ai_start_error_seq == before.ai_start_error_seq);
    assert(!g_cloud.cmd_history_count && !g_cloud.rtc_idle_calls && !g_cloud.last_dial_peer[0] && !g_ai313_wx_calls);
    assert(!xiaotai_lease_idle());
}

static void check_dial_blocked(void)
{
    const xiaotai_ui_snapshot_t before = snap_now();
    const uint8_t actions[] = {XIAOTAI_UI_DIAL, XIAOTAI_UI_WECHAT_AUDIO_DIAL};
    for (size_t i = 0; i < sizeof actions; ++i) {
        const xiaotai_ui_request_t req = dial_request(actions[i], 0);
        assert(!(before.actions & (UINT64_C(1) << req.action)));
        assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_INVALID_STATE);
    }
    settle();
    const xiaotai_ui_snapshot_t after = snap_now();
    assert(before.call.state == after.call.state && before.call.generation == after.call.generation);
    assert(before.room.state == after.room.state && before.room.generation == after.room.generation);
}

static void test_ai_audio_route(bool wechat, uint16_t index)
{
    ai313_setup(true);
    if (wechat && index) {
        xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
        ops.voip_call_by_ref = v3_voip_call_by_ref;
        ops.voip_cancel = ai313_wx_cancel;
        ops.rtc_send_command = ai313_rtc_send_cmd;
        xiaotai_live_set_cloud((xiaotai_cloud_service_session *)&g_cloud, &ops);
        const xiaotai_cloud_service_wechat_entry rows[] = {
            {.ref = {{11, 101}}, .name = "First"}, {.ref = {{11, 202}}, .name = "Second"},
        };
        assert(!xiaotai_live_set_wechat_entries(rows, 2));
        s_v3_voip_by_ref_calls = 0;
    }
    /* Preserve a nonzero error sequence across a successful retry and handoff. */
    g_cloud.ai_access_err = XIAOTAI_ERR_TIMEOUT;
    view_post(XIAOTAI_UI_AI_START, 0);
    assert(snap_now().ai_start_error_seq);
    g_cloud.ai_access_err = XIAOTAI_OK;
    ai313_start_active_ai();
    const xiaotai_ui_snapshot_t active = snap_now();
    assert(active.ai_start_error_seq && !active.ai_start_error);
    const xiaotai_ui_request_t req = dial_request(wechat ? XIAOTAI_UI_WECHAT_AUDIO_DIAL : XIAOTAI_UI_DIAL, index);
    assert(active.actions & (UINT64_C(1) << req.action));
    assert(!view_enqueue(&req, xiaotai_ui_post));
    settle();
    const xiaotai_ui_snapshot_t call = snap_now();
    assert(call.ai.state == XIAOTAI_UI_SESSION_IDLE && call.call.state == XIAOTAI_UI_CALL_DIALING);
    assert(call.call_is_wechat == wechat && !call.call.video && !call.call_video_dir);
    assert(!call.ai_start_error && call.ai_start_error_seq == active.ai_start_error_seq);
    assert(g_cloud.cmd_history_count == 1 && !strcmp(g_cloud.cmd_history[0], (const char *)ai_end.payload));
    assert(g_asm.pump_stops && g_media.stop_calls && g_cloud.rtc_idle_calls);
    if (!wechat) {
        assert(!strcmp(g_cloud.last_dial_peer, index ? "dev-dup" : "dev-living") && !g_cloud.last_dial_video);
    } else if (index) {
        assert(s_v3_voip_by_ref_calls == 1 && s_v3_last_wx_ref.opaque[1] == 202);
        assert(s_v3_last_wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO);
    } else {
        assert(g_ai313_wx_calls == 1 && g_ai313_wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO);
    }
    check_dial_blocked();
    view_post(XIAOTAI_UI_HANGUP, call.call.generation);
    assert(xiaotai_lease_idle());
}

static void test_ai_audio_rejections(void)
{
    ai313_setup(true);
    ai313_start_active_ai();
    const xiaotai_ui_snapshot_t active = snap_now();
    const uint8_t video[] = {XIAOTAI_UI_VIDEO_DIAL, XIAOTAI_UI_WECHAT_VIDEO_DIAL,
                             XIAOTAI_UI_DEVICE_VIDEO_SENDONLY, XIAOTAI_UI_DEVICE_VIDEO_SENDRECV};
    for (size_t i = 0; i < sizeof video; ++i) {
        const xiaotai_ui_request_t req = dial_request(video[i], 0);
        assert(!(active.actions & (UINT64_C(1) << req.action)));
        assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_INVALID_STATE);
    }
    const xiaotai_ui_request_t invalid[] = {
        dial_request(XIAOTAI_UI_DIAL, 1), /* known offline */
        dial_request(XIAOTAI_UI_WECHAT_AUDIO_DIAL, 1), /* missing route */
        dial_request(XIAOTAI_UI_DIAL, active.device_count),
        dial_request(XIAOTAI_UI_WECHAT_AUDIO_DIAL, active.wechat_count),
    };
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i)
        assert(xiaotai_ui_post(&invalid[i]) != XIAOTAI_OK);
    assert(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_WAITING, NULL, NULL));
    check_dial_blocked();
    assert(!xiaotai_live_set_setup(XIAOTAI_UI_SETUP_OFF, NULL, NULL));
    const xiaotai_ui_request_t stale = dial_request(XIAOTAI_UI_DIAL, 0);
    assert(!xiaotai_live_set_book(NULL, 0, NULL));
    assert(xiaotai_ui_post(&stale) == XIAOTAI_ERR_INVALID_STATE);
    check_dial_blocked();
    assert(!guide_shown());
    check_ai_unchanged(active);
    view_post(XIAOTAI_UI_AI_STOP, active.ai.generation);
    view_post(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    xiaotai_ui_wechat_view_t guide;
    assert(!xiaotai_ui_wechat_view(snap_now().revision, &guide));
    assert(guide.guide == XIAOTAI_UI_WECHAT_SHOW_MINI_PROGRAM);
}

/* A pending refresh or a truncated book cannot prove absence. */
static void test_wechat_empty_book(void)
{
    ai313_setup(false);
    const xiaotai_cloud_service_contact device = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "device"
    };
    const xiaotai_cloud_service_contact_stats partial = {.count = 1, .devices = 1, .dropped = 1};
    xiaotai_err_t err = xiaotai_live_set_book(&device, 1, &partial);
    assert(!err);
    view_post(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    assert(!guide_shown() && !g_cloud.last_dial_peer[0] && !g_ai313_wx_calls);

    err = xiaotai_live_set_book(&device, 1, NULL);
    assert(!err);
    const uint64_t book = snap_now().contacts_generation;
    set_link(true);
    const uint64_t ticket = live_contacts_begin(1);
    assert(ticket);
    view_post(XIAOTAI_UI_WECHAT_AUDIO_DIAL, book);
    assert(!guide_shown() && !g_cloud.last_dial_peer[0] && !g_ai313_wx_calls);
    err = live_contacts_commit(ticket, &device, 1, NULL, 0);
    assert(!err);
    view_post(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    xiaotai_ui_wechat_view_t guide = {0};
    err = xiaotai_ui_wechat_view(snap_now().revision, &guide);
    assert(!err && guide.guide == XIAOTAI_UI_WECHAT_PROMPT_SCAN_DEVICE);
    assert(!g_cloud.last_dial_peer[0] && !g_ai313_wx_calls && xiaotai_lease_idle());
}

static void test_ai_audio_conflicts(void)
{
    ai313_setup(false);
    ai313_start_active_ai();
    const xiaotai_ui_snapshot_t active = snap_now();
    const xiaotai_cloud_service_call_signal ring = {
        .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "incoming", .caller_id = "dev-living",
    };
    assert(!xiaotai_live_feed_call_signal(&ring));
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    check_dial_blocked();
    check_ai_unchanged(active);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    check_dial_blocked();

    ai313_setup(false);
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    check_dial_blocked();
    ai313_setup(false);
    assert(!xiaotai_live_set_book(NULL, 0, NULL));
    view_post(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    xiaotai_ui_wechat_view_t guide;
    assert(!xiaotai_ui_wechat_view(snap_now().revision, &guide));
    assert(guide.guide == XIAOTAI_UI_WECHAT_PROMPT_SCAN_DEVICE);
    test_wechat_empty_book();
}

static void check_first_wechat(bool ai, bool reorder)
{
    ai313_setup(false);
    set_link(true);
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.voip_call_by_ref = v3_voip_call_by_ref;
    ops.voip_cancel = ai313_wx_cancel;
    ops.rtc_send_command = ai313_rtc_send_cmd;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)&g_cloud, &ops);
    s_v3_voip_by_ref_calls = 0;
    const xiaotai_cloud_service_contact mixed[] = {
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "device"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "one", .name = "First"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "two", .name = "Second"},
    };
    const xiaotai_ui_snapshot_t book = commit_contacts(mixed, 3, 11);
    if (ai) ai313_start_active_ai();
    const xiaotai_ui_snapshot_t before = snap_now();
    const xiaotai_ui_request_t req = make_req(XIAOTAI_UI_WECHAT_AUDIO_DIAL, book.contacts_generation);
    xiaotai_err_t err = xiaotai_run(ai313_hold_owner_job, NULL);
    assert(!err);
    const bool held = xiaotai_signal_take(&g_ai313_owner_entered, 3000);
    assert(held);
    err = view_enqueue(&req, xiaotai_ui_post);
    assert(!err);
    if (reorder) {
        const xiaotai_cloud_service_contact swapped[] = {mixed[0], mixed[2], mixed[1]};
        const xiaotai_ui_snapshot_t after = commit_contacts(swapped, 3, 12);
        assert(after.contacts_generation != book.contacts_generation);
    }
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    const xiaotai_ui_snapshot_t now = snap_now();
    assert(!g_cloud.last_dial_peer[0] && !g_ai313_wx_calls && !guide_shown());
    if (reorder) {
        assert(!s_v3_voip_by_ref_calls && now.call.state == XIAOTAI_UI_CALL_IDLE);
        if (ai) check_ai_unchanged(before);
        else assert(xiaotai_lease_idle());
        return;
    }
    assert(now.ai.state == XIAOTAI_UI_SESSION_IDLE && now.call.state == XIAOTAI_UI_CALL_DIALING);
    assert(now.call_is_wechat && !now.call.video && !now.call_video_dir);
    assert(s_v3_voip_by_ref_calls == 1 && s_v3_last_wx_dir == XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO);
    assert(s_v3_last_wx_ref.opaque[0] == 11 && s_v3_last_wx_ref.opaque[1] == 1);
    view_post(XIAOTAI_UI_HANGUP, now.call.generation);
    assert(xiaotai_lease_idle());
}

static void test_ai_audio_queue(void)
{
    assert(!xiaotai_signal_init(&g_ai313_owner_entered));
    assert(!xiaotai_signal_init(&g_ai313_owner_release));
    check_first_wechat(false, false);
    check_first_wechat(false, true);
    check_first_wechat(true, false);
    check_first_wechat(true, true);
    enum { REPLACE, OFFLINE, UNSUPPORTED, STOP, DRAIN };
    for (unsigned i = REPLACE; i <= DRAIN; ++i) {
        ai313_setup(true);
        const uint64_t rtc = ai313_start_active_ai();
        const xiaotai_ui_snapshot_t active = snap_now();
        assert(!xiaotai_run(ai313_hold_owner_job, NULL));
        assert(xiaotai_signal_take(&g_ai313_owner_entered, 3000));
        const xiaotai_ui_request_t dial = dial_request(XIAOTAI_UI_DIAL, 0);
        if (i == STOP) {
            const xiaotai_ui_request_t stop = make_req(XIAOTAI_UI_AI_STOP, active.ai.generation);
            assert(!xiaotai_ui_post(&stop));
        }
        assert(!xiaotai_ui_post(&dial));
        if (i == REPLACE) {
            const xiaotai_cloud_service_contact other = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "new"};
            assert(!xiaotai_live_set_contacts(&other, 1));
        } else if (i == OFFLINE) {
            assert(!xiaotai_live_set_online(false, 0));
        } else if (i == UNSUPPORTED) {
            xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
            ops.call_request = NULL;
            xiaotai_live_set_cloud((xiaotai_cloud_service_session *)&g_cloud, &ops);
        } else if (i == DRAIN) {
            const xiaotai_ui_request_t second = dial_request(XIAOTAI_UI_WECHAT_AUDIO_DIAL, 0);
            assert(xiaotai_ui_post(&second) == XIAOTAI_ERR_BUSY);
            g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
        }
        xiaotai_signal_give(&g_ai313_owner_release);
        settle();
        if (i == STOP) {
            const xiaotai_ui_snapshot_t stopped = snap_now();
            assert(stopped.ai.state == XIAOTAI_UI_SESSION_IDLE && stopped.call.state == XIAOTAI_UI_CALL_IDLE);
            assert(!stopped.ai_start_error && stopped.ai_start_error_seq == active.ai_start_error_seq);
            assert(!g_cloud.last_dial_peer[0] && xiaotai_lease_idle());
        } else if (i != DRAIN) {
            check_ai_unchanged(active);
        } else {
            assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && !g_cloud.last_dial_peer[0]);
            check_dial_blocked();
            const xiaotai_ui_request_t video = dial_request(XIAOTAI_UI_WECHAT_VIDEO_DIAL, 0);
            assert(!(snap_now().actions & (UINT64_C(1) << video.action)));
            assert(xiaotai_ui_post(&video) == XIAOTAI_ERR_INVALID_STATE);
            assert(!xiaotai_live_set_online(false, 0));
            g_cloud.rtc_idle_err = XIAOTAI_OK;
            const xiaotai_cloud_service_rtc_event closed = {.generation = rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED};
            assert(!xiaotai_live_feed_rtc_event(&closed));
            settle();
            const xiaotai_ui_snapshot_t end = snap_now();
            assert(!end.ai_start_error && end.ai_start_error_seq == active.ai_start_error_seq);
            assert(!g_cloud.last_dial_peer[0] && !g_ai313_wx_calls && xiaotai_lease_idle());
        }
    }
    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
}
