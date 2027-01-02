// SPDX-License-Identifier: MIT
/* All accepted reasons map to the same generation-only owner event. */
#define STOP_CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); abort(); } } while (0)

static void stop_view_event(uint64_t rtc)
{
    STOP_CHECK(!xiaotai_event_emit("cloud.service.view_stop", NULL, &rtc, sizeof rtc));
    settle();
}

static void check_session_unchanged(void)
{
    const xiaotai_ui_snapshot_t before = snap_now();
    const uint64_t rtc = g_cloud.last_rtc_gen;
    const unsigned idle = g_cloud.rtc_idle_calls, pumps = g_asm.pump_stops, media = g_media.stop_calls;
    STOP_CHECK(rtc && !xiaotai_lease_idle());
    stop_view_event(rtc);
    const xiaotai_ui_snapshot_t after = snap_now();
    STOP_CHECK(before.call.state == after.call.state && before.call.generation == after.call.generation);
    STOP_CHECK(before.room.state == after.room.state && before.room.generation == after.room.generation);
    STOP_CHECK(before.ai.state == after.ai.state && before.ai.generation == after.ai.generation);
    STOP_CHECK(g_cloud.last_rtc_gen == rtc && g_cloud.rtc_idle_calls == idle && !xiaotai_lease_idle());
    STOP_CHECK(g_asm.pump_stops == pumps && g_media.stop_calls == media);
}

static void test_view_stop(void)
{
    for (unsigned playback = 0; playback < 2; ++playback) {
        boot_env(5000, 5000);
        live_set_view_playback_capable(playback != 0);
        stop_view_event(1);
        STOP_CHECK(xiaotai_lease_idle() && !g_cloud.rtc_idle_calls);
        view_post(XIAOTAI_UI_VIEW_OPEN, 0);
        const uint64_t rtc = g_cloud.last_rtc_gen;
        STOP_CHECK(rtc && snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
        STOP_CHECK(g_cloud.rtc_sub_audio_calls == playback && g_media.last_playback == playback);
        stop_view_event(rtc + (UINT64_C(1) << 32));
        STOP_CHECK(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE && !g_cloud.rtc_idle_calls);
        stop_view_event(rtc);
        STOP_CHECK(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
        stop_view_event(rtc);
        STOP_CHECK(g_cloud.rtc_sub_audio_calls == 2 * playback && !g_cloud.last_sub_audio_on);
        STOP_CHECK(g_cloud.rtc_idle_calls == 1 && g_asm.pump_stops == 1 && g_media.stop_calls == 1);
    }

    /* A stop that races the asynchronous talkback subscription must
     * retire its result without ever starting the pump. */
    boot_env(5000, 5000);
    STOP_CHECK(!xiaotai_signal_init(&g_cloud.sub_audio_entered));
    STOP_CHECK(!xiaotai_signal_init(&g_cloud.sub_audio_release));
    g_cloud.sub_audio_sigs_ready = g_cloud.block_sub_audio = true;
    const xiaotai_ui_request_t open = make_req(XIAOTAI_UI_VIEW_OPEN, 0);
    STOP_CHECK(!xiaotai_ui_post(&open) && xiaotai_signal_take(&g_cloud.sub_audio_entered, 2000));
    const uint64_t subscribing = g_cloud.last_rtc_gen;
    STOP_CHECK(!xiaotai_event_emit("cloud.service.view_stop", NULL, &subscribing, sizeof subscribing));
    owner_ping_only();
    g_cloud.block_sub_audio = false;
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    settle();
    STOP_CHECK(!g_asm.pump_starts && g_media.stop_calls == 1 && g_cloud.rtc_idle_calls == 1);
    STOP_CHECK(!g_cloud.last_sub_audio_on && g_cloud.rtc_sub_audio_calls == 2);
    STOP_CHECK(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    xiaotai_signal_deinit(&g_cloud.sub_audio_entered);
    xiaotai_signal_deinit(&g_cloud.sub_audio_release);

    /* A bound device returns to an idle listener with only a new link lease. */
    boot_env(5000, 5000);
    g_cloud.auto_rtc_connect = false;
    const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 9};
    STOP_CHECK(!xiaotai_live_set_binding(&bound));
    settle();
    const uint64_t rtc = g_cloud.last_rtc_gen;
    stop_view_event(rtc);
    STOP_CHECK(rtc && !g_cloud.rtc_idle_calls);
    view_connected(rtc);
    STOP_CHECK(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    stop_view_event(rtc);
    const xiaotai_ui_snapshot_t idle = snap_now();
    STOP_CHECK(idle.view.state == XIAOTAI_UI_SESSION_IDLE && idle.online);
    STOP_CHECK(idle.binding.state == XIAOTAI_UI_BOUND && idle.binding.generation == bound.generation);
    STOP_CHECK(g_cloud.rtc_idle_calls == 1 && g_media.stop_calls == 1 && g_asm.pump_stops == 1);
    STOP_CHECK(g_cloud.last_rtc_gen != rtc && g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);

    boot_env(5000, 5000);
    talk_with("peer");
    STOP_CHECK(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && !snap_now().call_is_wechat);
    check_session_unchanged();
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);

    boot_env(5000, 5000);
    install_extensions(&g_cloud);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 41);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    STOP_CHECK(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && snap_now().call_is_wechat);
    check_session_unchanged();
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);

    boot_env(5000, 5000);
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    STOP_CHECK(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    check_session_unchanged();
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);

    ai313_setup(false);
    ai313_start_active_ai();
    STOP_CHECK(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    check_session_unchanged();
}
#undef STOP_CHECK
