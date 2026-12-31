// SPDX-License-Identifier: MIT

static void test_drain_reset(enum view_pause point)
{
    pause_at = point;
    boot_env(300, 300);
    uint32_t *mock_ctx = (uint32_t *)malloc(sizeof *mock_ctx);
    assert(mock_ctx != NULL);
    *mock_ctx = 0xC10D5E55U;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)mock_ctx, &k_fake_cloud_ops);
    assert(xiaotai_signal_init(&view_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&view_resume) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&reset_entered) == XIAOTAI_OK);
    if (point == VIEW_DRAIN) {
        g_media.check_view = true;
        g_cloud.busy_once = true;
        g_media.start_status = XIAOTAI_MEDIA_IO;
        const xiaotai_ui_request_t req = make_req(XIAOTAI_UI_VIEW_OPEN, 0);
        assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    } else if (point == WX_REJECT) {
        install_extensions(mock_ctx);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 31);
        reject_busy = 1;
        static const xiaotai_cloud_service_voip_signal second = {
            .online_gen = 1, .kind = XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, .ref = {{1, 32}}};
        assert(!xiaotai_run(wx_job, (void *)&second));
    } else if (point == WX_DIAL || point == WX_CANCEL || point == ROOM_SYNC) {
        install_extensions(mock_ctx);
        xiaotai_ui_request_t req = make_req(20, snap_now().contacts_generation);
        if (point == ROOM_SYNC) req = make_req(22, 0);
        if (point == WX_CANCEL) {
            view_post(20, req.generation);
            assert(!xiaotai_live_set_online(false, 0));
            cancel_busy = 1;
            req = make_req(XIAOTAI_UI_HANGUP, wx_attempt);
        }
        assert(!xiaotai_ui_post(&req));
    } else if (point == CALL_INFO) {
        post_owner(XIAOTAI_UI_ANSWER, ring_from("reset"));
    } else if (point == CALL_REQUEST || point == CALL_CANCEL) {
        const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
        assert(!xiaotai_live_set_contacts(&peer, 1));
        settle();
        if (point == CALL_REQUEST) post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        else view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    } else {
        g_cloud.simulate_business_slot = true;
        view_post(XIAOTAI_UI_ROOM_JOIN, 0);
        join_ack();
        assert(g_cloud.renewing && atomic_load(&g_cloud.slot_occupied));
        uint64_t gen = snap_now().room.generation;
        if (point == ROOM_PTT) {
            xiaotai_ui_request_t talk = make_req(XIAOTAI_UI_ROOM_TALK, gen);
            assert(!xiaotai_ui_post(&talk));
            assert(xiaotai_signal_take(&view_entered, 2000));
        }
        xiaotai_ui_request_t leave = make_req(XIAOTAI_UI_ROOM_LEAVE, gen);
        assert(!xiaotai_ui_post(&leave));
    }
    if (point != ROOM_PTT) assert(xiaotai_signal_take(&view_entered, 2000));
    if (point == WX_REJECT) {
        /* HTTP is paused after a BUSY retry. The owner must still dispatch jobs. */
        assert(!xiaotai_run(on_settled, NULL));
        assert(xiaotai_signal_take(&s_settled, 500));
        assert(xiaotai_live_wait_workers_idle(0) == XIAOTAI_ERR_BUSY);
    }
    if (point == ROOM_LEAVE) {
        const uint64_t mask = (UINT64_C(1) << XIAOTAI_UI_ROOM_TALK) | (UINT64_C(1) << XIAOTAI_UI_ROOM_LISTEN) |
            (UINT64_C(1) << XIAOTAI_UI_ROOM_DISCONNECT) | (UINT64_C(1) << XIAOTAI_UI_ROOM_LEAVE);
        assert(!(snap_now().actions & mask));
    }
    if (point == CALL_CANCEL) {
        /* Waits for the cancel, and must not outlive the reset. */
        g_cloud.last_dial_peer[0] = '\0';
        const xiaotai_ui_request_t again = make_req(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        assert(!xiaotai_ui_post(&again));
    }
    if (point == ROOM_PTT || point == ROOM_LEAVE) {
        const int64_t until = xiaotai_time_us() + 1200000;
        while (!atomic_load(&g_cloud.idle_seq) && xiaotai_time_us() < until) xiaotai_delay_ms(2);
        assert(atomic_load(&g_cloud.idle_seq) && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    }

    atomic_store(&g_p0_3_reset_done, false);
    drain_reset_arg_t rarg = {.entered = &reset_entered, .cloud_ctx = mock_ctx};
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "drain_reset", .entry = drain_reset_thread, .arg = &rarg,
        .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &task) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&reset_entered, 2000));
    xiaotai_delay_ms(30);
    const bool early = atomic_load(&g_p0_3_reset_done);
    const unsigned idle_while_paused = atomic_load(&g_cloud.idle_seq);
    xiaotai_signal_give(&view_resume);

    const int64_t deadline = xiaotai_time_us() + 2000000;
    while (!atomic_load(&g_p0_3_reset_done) && xiaotai_time_us() < deadline) xiaotai_delay_ms(1);
    assert(atomic_load(&g_p0_3_reset_done));
    xiaotai_delay_ms(120);
    settle();
    fprintf(stderr, "view drain reset early=%d paused_idle=%u final_idle=%u media=%u\n",
            early, idle_while_paused, atomic_load(&g_cloud.idle_seq), g_media.stop_calls);
    assert(!early && xiaotai_lease_idle());
    if (point == VIEW_DRAIN) {
        assert(idle_while_paused == 2U && atomic_load(&g_cloud.idle_seq) == 2U && g_media.stop_calls == 1U);
    } else if (point == CALL_INFO || point == CALL_REQUEST) {
        assert(!g_cloud.rtc_start_calls && g_cloud.call_cancel_calls == (point == CALL_REQUEST ? 1U : 0U));
    } else if (point == CALL_CANCEL) {
        assert(g_cloud.call_cancel_calls == 1 && !g_cloud.last_dial_peer[0]);
    } else if (point == WX_DIAL || point == WX_CANCEL || point == ROOM_SYNC) {
        assert(!g_cloud.room_create_calls);
    } else if (point == WX_REJECT) {
        assert(wx_reject_count == 2 && !valid_invite);
    } else {
        assert(g_cloud.left_calls == 1 && g_cloud.room_leave_calls == 1 && !g_cloud.renewing);
        assert(!atomic_load(&g_cloud.slot_occupied));
    }
    xiaotai_signal_deinit(&reset_entered);
    xiaotai_signal_deinit(&view_entered);
    xiaotai_signal_deinit(&view_resume);
    pause_at = VIEW_NONE;
}

static void test_room_busy_retry_without_reset(enum view_pause point)
{
    pause_at = point;
    boot_env(300, 300);
    uint32_t *mock_ctx = (uint32_t *)malloc(sizeof *mock_ctx);
    assert(mock_ctx != NULL);
    *mock_ctx = 0xC10D5E55U;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)mock_ctx, &k_fake_cloud_ops);
    assert(xiaotai_signal_init(&view_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&view_resume) == XIAOTAI_OK);
    g_cloud.simulate_business_slot = true;
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    assert(g_cloud.renewing && atomic_load(&g_cloud.slot_occupied));
    const uint64_t gen = snap_now().room.generation;
    if (point == ROOM_PTT) {
        xiaotai_ui_request_t talk = make_req(XIAOTAI_UI_ROOM_TALK, gen);
        assert(!xiaotai_ui_post(&talk));
        assert(xiaotai_signal_take(&view_entered, 2000));
    }
    xiaotai_ui_request_t leave = make_req(XIAOTAI_UI_ROOM_LEAVE, gen);
    assert(!xiaotai_ui_post(&leave));
    if (point != ROOM_PTT) assert(xiaotai_signal_take(&view_entered, 2000));

    const int64_t until = xiaotai_time_us() + 1200000;
    while (!atomic_load(&g_cloud.idle_seq) && xiaotai_time_us() < until) xiaotai_delay_ms(2);
    assert(atomic_load(&g_cloud.idle_seq) && snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.left_calls == 0 && g_cloud.room_leave_calls == 0 && g_cloud.renewing);
    assert(atomic_load(&g_cloud.slot_occupied));

    xiaotai_signal_give(&view_resume);
    const int64_t dl = xiaotai_time_us() + 1500000;
    while ((atomic_load(&g_cloud.slot_occupied) || g_cloud.renewing ||
            g_cloud.left_calls < 1 || g_cloud.room_leave_calls < 1) &&
           xiaotai_time_us() < dl) {
        xiaotai_delay_ms(5);
    }
    settle();
    assert(g_cloud.left_calls == 1 && g_cloud.room_leave_calls == 1 && !g_cloud.renewing);
    assert(!atomic_load(&g_cloud.slot_occupied));

    /* Subsequent room join must succeed cleanly once drained. */
    pause_at = VIEW_NONE;
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE && g_cloud.renewing);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && !g_cloud.renewing);
    assert(!atomic_load(&g_cloud.slot_occupied));

    xiaotai_live_reset();
    free(mock_ctx);
    xiaotai_signal_deinit(&view_entered);
    xiaotai_signal_deinit(&view_resume);
}

static void test_view_frames(void)
{
    view_devices_init();
    view_reset_media_stats();
    xiaotai_framework_reset();
    xiaotai_live_reset();
    xiaotai_live_pump_t pump;
    assert(xiaotai_net_live_pump_get(&pump) == XIAOTAI_OK);
    assert(xiaotai_live_business_install(asm_net_snapshot_cb, &pump) == XIAOTAI_OK);
    const xiaotai_framework_config_t fw = {0};
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);
    memset(&g_cloud, 0, sizeof g_cloud);
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)1, &k_fake_cloud_ops);
    const xiaotai_live_media_ops_t media = xiaotai_live_media_ops_production();
    xiaotai_live_set_media(&media);
    assert(reg_module_init() == XIAOTAI_OK);
    xiaotai_ui_request_t vol = make_req(XIAOTAI_UI_SET_OUTPUT, 0);
    vol.value = 80U;
    vol.muted = 0U;
    assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
    settle();

    for (unsigned i = 0; i < 2; ++i) {
        if (i) view_use_jpeg();
        const unsigned sub_before = g_cloud.rtc_sub_audio_calls;
        view_post(XIAOTAI_UI_VIEW_OPEN, 0);
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);
        view_assert_inactive(g_cloud.last_rtc_gen);
        assert(view_video_frames() == 0);
        view_connected(g_cloud.last_rtc_gen);
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
        assert(g_cloud.rtc_sub_audio_calls == sub_before + 1U);
        assert(g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);

        /* Inject real 8kHz G.711 A-law downlink frames (0x80 decodes to non-zero PCM16). */
        const unsigned writes_before = view_speaker_writes();
        const unsigned nonzero_before = view_speaker_nonzero_pcm();
        assert(view_inject_downlink_pcma(g_cloud.last_rtc_gen, 0x80U) == 0);
        assert(view_inject_downlink_pcma(g_cloud.last_rtc_gen, 0x80U) == 0);

        const int64_t deadline = xiaotai_time_us() + 2000000;
        while ((view_video_frames() < 3 || view_audio_frames() < 1 ||
                view_speaker_writes() < writes_before + 2U ||
                view_speaker_nonzero_pcm() <= nonzero_before) &&
               xiaotai_time_us() < deadline) {
            xiaotai_delay_ms(5);
        }
        fprintf(stderr, "view %s before=0 active=%u audio_up=%u spk_writes=%u spk_nz=%u\n",
                i ? "MJPEG" : "H264", view_video_frames(), view_audio_frames(),
                view_speaker_writes(), view_speaker_nonzero_pcm());
        assert(view_video_frames() >= 3 && view_audio_frames() >= 1);
        assert(view_speaker_writes() >= writes_before + 2U && view_speaker_nonzero_pcm() > nonzero_before);
        assert(view_speaker_enabled() && !view_speaker_muted() && view_speaker_volume() == 80U);

        /* Mute and unmute mid-session without crashing or disrupting video/uplink audio. */
        if (i == 0) {
            vol.value = 80U;
            vol.muted = 1U;
            assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
            settle();
            const unsigned w_mute = view_speaker_writes();
            assert(view_inject_downlink_pcma(g_cloud.last_rtc_gen, 0x80U) == 0);
            const int64_t m_dl = xiaotai_time_us() + 1000000;
            while (view_speaker_writes() <= w_mute && xiaotai_time_us() < m_dl) xiaotai_delay_ms(5);
            assert(view_speaker_writes() > w_mute && view_speaker_muted() && view_speaker_volume() == 0U);

            vol.value = 70U;
            vol.muted = 0U;
            assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
            settle();
            const unsigned w_unmute = view_speaker_writes();
            assert(view_inject_downlink_pcma(g_cloud.last_rtc_gen, 0x80U) == 0);
            const int64_t u_dl = xiaotai_time_us() + 1000000;
            while (view_speaker_writes() <= w_unmute && xiaotai_time_us() < u_dl) xiaotai_delay_ms(5);
            assert(view_speaker_writes() > w_unmute && !view_speaker_muted() && view_speaker_volume() == 70U);
            vol.value = 80U;
            assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
            settle();
        }

        view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
        assert(g_cloud.rtc_sub_audio_calls == sub_before + 2U);
        assert(g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
        assert(!view_speaker_enabled() && view_speaker_opens() == view_speaker_closes());
        view_assert_inactive(g_cloud.last_rtc_gen);
        unsigned stopped = view_video_frames();
        unsigned spk_stopped = view_speaker_writes();
        xiaotai_delay_ms(80);
        assert(view_video_frames() == stopped && view_speaker_writes() == spk_stopped);
        fprintf(stderr, "view %s after stop delta=0\n", i ? "MJPEG" : "H264");
    }

    /* Hardware without speaker / playback capability disabled: safe degradation
     * preserves live_view video + uplink audio without claiming AUDIO_OUT or subscribing 14. */
    view_set_speaker_present(false);
    live_set_view_playback_capable(false);
    const unsigned sub_no_spk = g_cloud.rtc_sub_audio_calls;
    const unsigned opens_no_spk = view_speaker_opens();
    const unsigned vid_no_spk = view_video_frames();
    const unsigned aud_no_spk = view_audio_frames();
    view_resources = 0U;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert((view_resources & XIAOTAI_RESOURCE_AUDIO_OUT) == 0U);
    view_connected(g_cloud.last_rtc_gen);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.rtc_sub_audio_calls == sub_no_spk);
    assert(view_speaker_opens() == opens_no_spk);
    /* Stray downlink PCMA must be cleanly rejected (INACTIVE), never crash. */
    assert(view_inject_downlink_pcma(g_cloud.last_rtc_gen, 0x80U) == 2 /* XIAOTAI_FRAME_INACTIVE */);
    const int64_t ns_dl = xiaotai_time_us() + 2000000;
    while ((view_video_frames() < vid_no_spk + 3U || view_audio_frames() < aud_no_spk + 1U) &&
           xiaotai_time_us() < ns_dl) {
        xiaotai_delay_ms(5);
    }
    assert(view_video_frames() >= vid_no_spk + 3U && view_audio_frames() >= aud_no_spk + 1U);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.rtc_sub_audio_calls == sub_no_spk);
    view_set_speaker_present(true);
    live_set_view_playback_capable(true);
}

static void test_failed_dial_target(void)
{
    boot_env(5000, 5000);
    xiaotai_cloud_service_contact contact = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "dev-a", .name = "Kitchen",
    };
    contact.peer_video.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_H264;
    live_set_video_caps((xiaotai_media_video_capabilities_t){.up_mask = 2});
    g_cloud.call_request_err = XIAOTAI_FAIL;
    assert(!xiaotai_live_set_contacts(&contact, 1U));
    view_post(XIAOTAI_UI_VIDEO_DIAL, snap_now().contacts_generation);
    const xiaotai_ui_snapshot_t first = snap_now();
    assert(first.call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
    assert(!strcmp(first.call.peer, "Kitchen") && first.call.video && !first.call_is_wechat);
    contact.name[0] = 0;
    strcpy(contact.id, "dev-b");
    assert(!xiaotai_live_set_contacts(&contact, 1U));
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    const xiaotai_ui_snapshot_t second = snap_now();
    assert(first.call.generation != second.call.generation && !second.call.video);
    assert(!strcmp(second.call.peer, "dev-b"));
    live_set_video_caps((xiaotai_media_video_capabilities_t){0});
    const xiaotai_ui_request_t req = make_req(XIAOTAI_UI_VIDEO_DIAL, snap_now().contacts_generation);
    assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!snap_now().call.video);
}

static void test_call_memory_flag(void)
{
    boot_env(5000, 5000);
    for (unsigned i = 0; i < 4; ++i) {
        g_media.prepare_status = i == 0U ? XIAOTAI_MEDIA_NO_MEMORY :
                                 i == 3U ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK;
        g_asm.pump_start_err = i == 1U ? XIAOTAI_ERR_NO_MEM : XIAOTAI_OK;
        g_cloud.call_info_err = i == 2U ? XIAOTAI_FAIL : XIAOTAI_OK;
        xiaotai_cloud_service_call_signal ring = {
            .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
            .room_id = "memory-0", .caller_id = "peer",
        };
        ring.room_id[7] += i;
        assert(!xiaotai_live_feed_call_signal(&ring));
        settle();
        const uint64_t gen = snap_now().call.generation;
        view_post(XIAOTAI_UI_ANSWER, gen);
        const xiaotai_ui_snapshot_t s = wait_for_call_state(gen, XIAOTAI_UI_CALL_IDLE, 2000U);
        assert(s.call.end_reason == (i == 2U ? XIAOTAI_UI_CLOUD_FAILED : XIAOTAI_UI_MEDIA_FAILED));
        assert(s.no_memory == (i < 2U));
        if (i == 0U) {
            const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
            assert(!xiaotai_live_set_contacts(&peer, 1U));
            view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
            const xiaotai_ui_snapshot_t dial = snap_now();
            assert(dial.call.state == XIAOTAI_UI_CALL_DIALING && !dial.no_memory);
            view_post(XIAOTAI_UI_HANGUP, dial.call.generation);
            assert(snap_now().call.end_reason == XIAOTAI_UI_LOCAL_HANGUP && !snap_now().no_memory);
        }
    }
}

static unsigned rejected_outputs;

static xiaotai_media_status_t reject_output(unsigned percent, bool muted)
{
    ++rejected_outputs;
    (void)percent;
    (void)muted;
    return XIAOTAI_MEDIA_IO;
}

static xiaotai_err_t load_output(const char *key, int32_t fallback, int32_t *value)
{
    (void)fallback;
    if (!strcmp(key, "volume")) *value = 17;
    else if (!strcmp(key, "muted")) *value = 1;
    else return XIAOTAI_ERR_NOT_FOUND;
    return XIAOTAI_OK;
}

static void test_rejected_output(void)
{
    boot_env(5000, 5000);
    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.set_output = reject_output;
    xiaotai_live_set_media(&media);
    const xiaotai_ui_snapshot_t initial = snap_now();
    rejected_outputs = 0;
    assert(live_restore_settings(XIAOTAI_NEED_AUDIO_OUT, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(!live_restore_settings(XIAOTAI_NEED_AUDIO_OUT, load_output));
    assert(rejected_outputs == 1);
    const xiaotai_ui_snapshot_t restored = snap_now();
    xiaotai_ui_settings_view_t settings;
    assert(!xiaotai_ui_settings_view(restored.settings_revision, &settings));
    assert(restored.volume_percent == initial.volume_percent && restored.muted == initial.muted);
    assert(settings.volume_percent == initial.volume_percent && settings.speaker_enabled == !initial.muted);
    const uint8_t keys[] = {0U, XIAOTAI_UI_SETTING_VOLUME, XIAOTAI_UI_SETTING_SPEAKER_ENABLED};
    for (unsigned i = 0; i < sizeof keys; ++i) {
        const xiaotai_ui_snapshot_t before = snap_now();
        xiaotai_ui_request_t req = make_req(i ? XIAOTAI_UI_SETTING_SET : XIAOTAI_UI_SET_OUTPUT, 0);
        req.value = i == 2U ? before.muted : (before.volume_percent + 1U) % 100U;
        req.muted = i ? keys[i] : !before.muted;
        assert(!xiaotai_ui_post(&req));
        settle();
        const xiaotai_ui_snapshot_t after = snap_now();
        assert(after.volume_percent == before.volume_percent && after.muted == before.muted);
        assert(after.revision > before.revision && after.settings_revision > before.settings_revision);
    }
}

static void test_rejected_session_start(void)
{
    boot_env(5000, 5000);
    atomic_store(&refuse_foreground, true);
    const unsigned before = snap_now().last_failures;
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(snap_now().last_failures == before + 1U);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().last_failures == before + 2U);
    atomic_store(&refuse_foreground, false);
}

static void check_passive_retry(bool ok, unsigned line)
{
    if (!ok) {
        fprintf(stderr, "passive view retry check failed at %s:%u\n", __FILE__, line);
        abort();
    }
}

static void expect_passive_retry(unsigned seconds)
{
    const unsigned starts = g_cloud.rtc_start_calls;
    xiaotai_os_host_advance_us(seconds * 1000000LL - 200000);
    settle();
    check_passive_retry(g_cloud.rtc_start_calls == starts, __LINE__);
    xiaotai_os_host_advance_us(300000);
    settle();
    check_passive_retry(g_cloud.rtc_start_calls == starts + 1U &&
                        g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, __LINE__);
}

static void test_passive_retry_after_hangup(void)
{
    const xiaotai_ui_binding_t bound = {
        .state = XIAOTAI_UI_BOUND, .delivery = XIAOTAI_UI_DELIVERY_CONFIRMED,
    };
    boot_env(300, 300);
    g_cloud.auto_rtc_connect = false;
    g_cloud.rtc_start_err = XIAOTAI_ERR_BUSY;
    check_passive_retry(xiaotai_live_set_binding(&bound) == XIAOTAI_OK, __LINE__);
    settle();
    check_passive_retry(g_cloud.rtc_start_calls == 1U, __LINE__);
    const unsigned delays[] = {1, 2, 4, 8, 16, 30, 30};
    for (size_t i = 0; i < sizeof delays / sizeof delays[0]; ++i) {
        expect_passive_retry(delays[i]);
    }

    boot_env(300, 300);
    g_cloud.auto_rtc_connect = false;
    const xiaotai_cloud_service_contact peer = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer", .online_known = true, .online = true,
    };
    check_passive_retry(xiaotai_live_set_contacts(&peer, 1) == XIAOTAI_OK, __LINE__);
    check_passive_retry(xiaotai_live_set_binding(&bound) == XIAOTAI_OK, __LINE__);
    settle();
    for (unsigned i = 0; i < 5; ++i) {
        view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        check_passive_retry(snap_now().call.state == XIAOTAI_UI_CALL_DIALING, __LINE__);
        const unsigned starts = g_cloud.rtc_start_calls;
        g_cloud.rtc_start_err = XIAOTAI_ERR_BUSY;
        view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
        check_passive_retry(snap_now().call.state == XIAOTAI_UI_CALL_IDLE &&
                            g_cloud.rtc_start_calls == starts + 1U, __LINE__);
        g_cloud.rtc_start_err = XIAOTAI_OK;
        expect_passive_retry(1);
        live_lock_acquire();
        check_passive_retry(g_live.view.passive_retry_count == 1U, __LINE__);
        live_lock_release();
        const xiaotai_cloud_service_rtc_event ready = {
            .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY, .result = XIAOTAI_OK,
        };
        check_passive_retry(xiaotai_live_feed_rtc_event(&ready) == XIAOTAI_OK, __LINE__);
        settle();
        live_lock_acquire();
        check_passive_retry(g_live.view.passive_retry_count == 0U, __LINE__);
        live_lock_release();
    }
    xiaotai_live_reset();
    xiaotai_framework_reset();
}

static void test_view_start(void)
{
    test_passive_retry_after_hangup();
    boot_env(300, 300);
    g_cloud.auto_rtc_connect = false;
    g_media.check_view = true;
    for (unsigned i = 0; i < 2; ++i) {
        view_post(XIAOTAI_UI_VIEW_OPEN, 0);
        const uint64_t rtc = g_cloud.last_rtc_gen;
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);
        if (i) view_connected(rtc - 1);
        assert(g_media.prepare_calls == i);
        view_connected(rtc);
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
        view_connected(rtc);
        view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
        view_connected(rtc);
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
        assert(g_media.prepare_calls == i + 1 && g_media.start_calls == i + 1 && g_media.stop_calls == i + 1);
        assert(g_asm.pump_starts == i + 1 && g_asm.pump_stops == i + 1 && g_cloud.rtc_idle_calls == i + 1);
    }

    enum { NO_MEDIA, NO_PUMP, PREPARE, START, PUMP };
    for (int stage = NO_MEDIA; stage <= PUMP; ++stage) {
        boot_env(300, 300);
        g_media.check_view = true;
        if (stage == NO_MEDIA) xiaotai_live_set_media(NULL);
        if (stage == NO_PUMP) xiaotai_live_set_assembly(NULL);
        if (stage == PREPARE) g_media.prepare_status = XIAOTAI_MEDIA_NO_MEMORY;
        if (stage == START) g_media.start_status = XIAOTAI_MEDIA_BUSY;
        if (stage == PUMP) g_asm.pump_start_err = XIAOTAI_ERR_NO_MEM;
        g_media.stop_status = XIAOTAI_MEDIA_TIMEOUT;
        g_cloud.rtc_idle_err = XIAOTAI_FAIL;
        view_post(XIAOTAI_UI_VIEW_OPEN, 0);
        const xiaotai_ui_snapshot_t s = snap_now();
        assert(s.view.state == XIAOTAI_UI_SESSION_IDLE && !s.view_video && !s.view.elapsed_s);
        assert(xiaotai_lease_idle() && g_cloud.rtc_idle_calls == (stage != NO_MEDIA));
        assert(g_media.prepare_calls == (stage >= PREPARE) && g_media.start_calls == (stage >= START));
        assert(g_media.stop_calls == (stage >= START) && g_asm.pump_starts == (stage == PUMP));
        xiaotai_live_diagnostics_t d;
        xiaotai_live_get_diagnostics(&d);
        assert(d.media_failures == 1 && d.last_media_failed_generation == s.view.generation);
        assert(d.original_media_status == (stage == PREPARE ? XIAOTAI_MEDIA_NO_MEMORY :
               stage == START ? XIAOTAI_MEDIA_BUSY : stage == NO_MEDIA ? XIAOTAI_MEDIA_UNSUPPORTED : XIAOTAI_MEDIA_IO));
        assert(d.cleanup_media_status == (stage >= START ? XIAOTAI_MEDIA_TIMEOUT : XIAOTAI_MEDIA_OK));
        assert(d.cleanup_cloud_err == (stage == NO_MEDIA ? XIAOTAI_OK : XIAOTAI_FAIL));
        assert(d.cleanup_pump_err == (stage == PUMP ? XIAOTAI_ERR_NO_MEM :
               stage == NO_PUMP ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_OK));
    }

    boot_env(300, 300);
    g_media.check_view = true;
    g_cloud.busy_once = true;
    g_media.start_status = XIAOTAI_MEDIA_IO;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    xiaotai_delay_ms(250);
    settle();
    xiaotai_live_diagnostics_t drain;
    xiaotai_live_get_diagnostics(&drain);
    assert(drain.original_media_status == XIAOTAI_MEDIA_IO && drain.cleanup_cloud_err == XIAOTAI_ERR_BUSY);
    assert(g_cloud.rtc_idle_calls == 2 && g_media.stop_calls == 1 && xiaotai_lease_idle());

    boot_env(300, 300);
    g_media.check_view = true;
    g_media.revoke_in_start = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_media.stop_calls == 1 && g_asm.pump_starts == 0 && g_cloud.rtc_idle_calls == 1);
    g_media.revoke_in_start = false;
    g_media.check_view = false;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);

    boot_env(300, 300);
    g_media.check_view = true;
    g_media.end_in_pump = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_media.stop_calls == 1 && g_asm.pump_stops == 1 && g_cloud.rtc_idle_calls == 1);
    g_media.end_in_pump = false;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
}

typedef struct {
    const char *name;
    uint32_t resources;
    xiaotai_err_t err;
} preempt_job_ctx_t;

static void preempt_on_owner(void *ctx)
{
    preempt_job_ctx_t *job = (preempt_job_ctx_t *)ctx;
    const xiaotai_lease_request_t req = {
        .name = job->name,
        .generation = 1U,
        .resources = job->resources,
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + 3000000LL,
    };
    xiaotai_lease_key_t key = {0};
    job->err = xiaotai_lease_request(&req, &key);
    if (job->err == XIAOTAI_OK) {
        xiaotai_lease_snapshot_t snap = {0};
        if (xiaotai_lease_snapshot(key, &snap) == XIAOTAI_OK) {
            if (snap.pending != 0U) (void)xiaotai_lease_cancel(key);
            else if (snap.held != 0U) (void)xiaotai_lease_confirm_return(key, snap.held);
        }
    }
}

static void test_view_downlink_intercom(void)
{
    /* 1. Normal H5 live_view: claims AUDIO_OUT, prepares decode_audio+playback,
     *    subscribes stream 14 after media/pump ready, and unsubscribes on close. */
    boot_env(300, 300);
    g_cloud.auto_rtc_connect = false;
    view_resources = 0U;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert((view_resources & (XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT |
                              XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_LINK)) ==
           (XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT |
            XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_LINK));
    assert(g_cloud.rtc_sub_audio_calls == 0U);
    view_connected(g_cloud.last_rtc_gen);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_media.last_decode_audio && g_media.last_playback);
    assert(g_media.start_calls == 1U && g_asm.pump_starts == 1U);
    assert(g_cloud.rtc_sub_audio_calls == 1U);
    assert(g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);

    atomic_store(&held_audio_gen, 0);
    atomic_store(&check_unsubscribe, true);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    atomic_store(&check_unsubscribe, false);
    assert(atomic_load(&held_audio_gen) == g_cloud.last_rtc_gen);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 2U);
    assert(g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    assert(g_asm.pump_stops == 1U && g_media.stop_calls == 1U && g_cloud.rtc_idle_calls == 1U);

    /* 2. Network/RTC disconnect (RTC_ENDED) cleans up pump, media, lease and unsubscribes. */
    boot_env(300, 300);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    const uint64_t ended_rtc = g_cloud.last_rtc_gen;
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);
    const xiaotai_cloud_service_rtc_event ended_ev = {
        .generation = ended_rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_FAIL,
    };
    assert(xiaotai_live_feed_rtc_event(&ended_ev) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_asm.pump_stops == 1U && g_media.stop_calls == 1U && g_cloud.rtc_idle_calls == 1U);
    assert(g_cloud.rtc_sub_audio_calls == 2U && !g_cloud.last_sub_audio_on);

    /* 3. Subscribe stream 14 failure rolls back media, RTC and lease without ever starting pump. */
    boot_env(300, 300);
    g_cloud.rtc_sub_audio_err = XIAOTAI_FAIL;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    const xiaotai_ui_snapshot_t failed_snap = snap_now();
    assert(failed_snap.view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U);
    assert(g_asm.pump_starts == 0U && g_asm.pump_stops == 0U);
    assert(g_media.start_calls == 1U && g_media.stop_calls == 1U);
    assert(g_cloud.rtc_idle_calls == 1U);
    xiaotai_live_diagnostics_t diag;
    xiaotai_live_get_diagnostics(&diag);
    assert(diag.media_failures == 1U && diag.original_media_status == XIAOTAI_MEDIA_IO &&
           diag.cleanup_cloud_err == XIAOTAI_FAIL);

    /* 4. Revocation mid-subscribe cleans up without leaks, never starts pump, and recovers cleanly. */
    boot_env(300, 300);
    g_cloud.revoke_in_sub_audio = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_asm.pump_starts == 0U && g_asm.pump_stops == 0U && g_media.stop_calls == 1U && g_cloud.rtc_idle_calls == 1U);
    assert(!g_cloud.last_sub_audio_on);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 5a. Preemption: active live_view -> incoming device call RINGING (continues) -> ANSWER -> call TALKING. */
    boot_env(500, 500);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);
    const xiaotai_cloud_service_call_signal dev_in = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-preempt-call", .caller_id = "peer-call", .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&dev_in) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_media.stop_calls >= 1U && g_asm.pump_stops >= 1U);
    assert(g_cloud.last_sub_audio_stream == 10U && g_cloud.last_sub_audio_on);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());

    /* 5b. Preemption: active live_view -> incoming WeChat VoIP -> ANSWER -> wechat TALKING. */
    boot_env(500, 500);
    install_extensions(&g_cloud);
    g_media.preferred = XIAOTAI_VIDEO_H264;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0U, 9U, false);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    assert(g_media.stop_calls >= 1U && g_asm.pump_stops >= 1U);
    assert(g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_cloud.last_sub_audio_stream == 0U && g_cloud.last_sub_audio_on);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());

    /* 5c. Preemption into ai_talk: higher-priority ai preempts view (unsub 14, stop media/pump), then AI_START runs. */
    boot_env(500, 500);
    g_cloud.auto_ai_handshake = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);
    preempt_job_ctx_t p_ai = {.name = "ai", .resources = XIAOTAI_RESOURCE_AUDIO_OUT, .err = XIAOTAI_FAIL};
    assert(xiaotai_run(preempt_on_owner, &p_ai) == XIAOTAI_OK);
    settle();
    assert(p_ai.err == XIAOTAI_OK);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 2U && g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    assert(g_media.stop_calls == 1U && g_asm.pump_stops == 1U && g_cloud.rtc_idle_calls == 1U);
    view_post(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.last_sub_audio_stream == 1U && g_cloud.last_sub_audio_on);
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 5d. Preemption into room: higher-priority room preempts view (unsub 14, stop media/pump), then ROOM_JOIN runs. */
    boot_env(500, 500);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .id = "room-preempt-1", .code = "123456", .version = 1, .assigned = true,
    };
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    preempt_job_ctx_t p_room = {.name = "room", .resources = XIAOTAI_RESOURCE_AUDIO_OUT, .err = XIAOTAI_FAIL};
    assert(xiaotai_run(preempt_on_owner, &p_room) == XIAOTAI_OK);
    settle();
    assert(p_room.err == XIAOTAI_OK);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 2U && g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    assert(g_media.stop_calls == 1U && g_asm.pump_stops == 1U && g_cloud.rtc_idle_calls == 1U);
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 6. Safe degradation: playback capability disabled + muted toggle. */
    boot_env(300, 300);
    live_set_view_playback_capable(false);
    view_resources = 0U;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert((view_resources & XIAOTAI_RESOURCE_AUDIO_OUT) == 0U);
    assert(!g_media.last_decode_audio && !g_media.last_playback);
    assert(g_cloud.rtc_sub_audio_calls == 0U);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 0U);

    live_set_view_playback_capable(true);
    xiaotai_ui_request_t mute_req = make_req(XIAOTAI_UI_SET_OUTPUT, 0);
    mute_req.value = 0U;
    mute_req.muted = 1U;
    assert(xiaotai_ui_post(&mute_req) == XIAOTAI_OK);
    settle();
    assert(g_media.muted && g_media.volume == 0U);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE && g_media.muted);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);
    mute_req.value = 75U;
    mute_req.muted = 0U;
    assert(xiaotai_ui_post(&mute_req) == XIAOTAI_OK);
    settle();
    assert(!g_media.muted && g_media.volume == 75U);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    puts("  [pass] view_downlink_intercom");
}

static void owner_ping_only(void)
{
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_settled, 300U));
}

static void test_p1_1_view_async_nonblocking_owner(void)
{
    /* 1a. Slow/blocking rtc_subscribe_audio(14, true) MUST NOT block business owner thread,
     *     and real incoming call ANSWER must proceed into ANSWERING without starving. */
    boot_env(1500, 1500);
    assert(xiaotai_signal_init(&g_cloud.sub_audio_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_cloud.sub_audio_release) == XIAOTAI_OK);
    g_cloud.sub_audio_sigs_ready = true;
    g_cloud.block_sub_audio = true;

    const xiaotai_ui_request_t open_req = make_req(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(xiaotai_ui_post(&open_req) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 1500U));

    /* While subscribe(14, true) is blocked on worker, owner MUST stay responsive. */
    xiaotai_ui_request_t vol = make_req(XIAOTAI_UI_SET_OUTPUT, 0);
    vol.value = 66U;
    vol.muted = 0U;
    assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().volume_percent == 66U);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);

    /* Incoming call + real ANSWER during blocked subscribe(14, true) MUST NOT block owner. */
    const xiaotai_cloud_service_call_signal dev_in = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-p1-1", .caller_id = "peer-p1-1", .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&dev_in) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const xiaotai_ui_request_t ans = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(xiaotai_ui_post(&ans) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);

    /* Release blocked subscribe(14, true); subsequent unsub(14, false) + call sub(10, true) proceed cleanly. */
    g_cloud.block_sub_audio = false;
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());

    /* 1b. Slow/blocking rtc_subscribe_audio(14, false) on VIEW_CLOSE MUST NOT block owner thread. */
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    g_cloud.block_sub_audio = true;
    const xiaotai_ui_request_t close_req = make_req(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(xiaotai_ui_post(&close_req) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 1500U));

    vol.value = 55U;
    assert(xiaotai_ui_post(&vol) == XIAOTAI_OK);
    owner_ping_only();
    assert(snap_now().volume_percent == 55U);

    g_cloud.block_sub_audio = false;
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    xiaotai_signal_deinit(&g_cloud.sub_audio_entered);
    xiaotai_signal_deinit(&g_cloud.sub_audio_release);
    g_cloud.sub_audio_sigs_ready = false;
    puts("  [pass] p1_1_view_async_nonblocking_owner");
}

static void test_p1_2_view_no_stream10_before_sub14(void)
{
    /* 2a. Stream-14 subscribe MUST finish BEFORE pump_start is ever called. */
    boot_env(300, 300);
    vt_reset();
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const int i_sub = vt_first(VT_SUB_14);
    const int i_pump = vt_first(VT_PUMP_START);
    assert(i_sub >= 0 && i_pump >= 0 && i_sub < i_pump);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);

    /* 2b. Failed stream-14 subscribe MUST NEVER start the pump (zero stream-10 misplay window). */
    boot_env(300, 300);
    vt_reset();
    g_cloud.rtc_sub_audio_err = XIAOTAI_FAIL;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_asm.pump_starts == 0U && g_asm.pump_stops == 0U);
    assert(vt_first(VT_PUMP_START) == -1);
    puts("  [pass] p1_2_view_no_stream10_before_sub14");
}

static void test_p1_3_real_entry_preemption(void)
{
    /* 3a. Real XIAOTAI_UI_AI_START preempts active live_view directly (no synthetic activity_begin). */
    boot_env(500, 500);
    g_cloud.auto_ai_handshake = true;
    const xiaotai_cloud_service_contact dev = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "dev-1"};
    assert(xiaotai_live_set_contacts(&dev, 1U) == XIAOTAI_OK);
    settle();
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_AI_START)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_INVITE)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_DIAL)) != 0U);
    assert((s.actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN)) == 0U);

    view_post(XIAOTAI_UI_AI_START, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.last_sub_audio_stream == 1U && g_cloud.last_sub_audio_on);
    /* Lower-priority VIEW_OPEN must stay blocked while AI is active. */
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN)) == 0U);
    const xiaotai_ui_request_t blocked_view = make_req(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(xiaotai_ui_post(&blocked_view) != XIAOTAI_OK);
    settle();
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 3b. Real XIAOTAI_UI_ROOM_JOIN preempts active live_view directly. */
    boot_env(500, 500);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .id = "room-p1-3", .code = "223344", .version = 1, .assigned = true,
    };
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    /* Lower-priority VIEW_OPEN must NOT preempt active room. */
    assert((snap_now().actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN)) == 0U);
    assert(xiaotai_ui_post(&blocked_view) != XIAOTAI_OK);
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* 3c. Real XIAOTAI_UI_DIAL preempts active live_view directly. */
    boot_env(500, 500);
    assert(xiaotai_live_set_contacts(&dev, 1U) == XIAOTAI_OK);
    settle();
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());
    puts("  [pass] p1_3_real_entry_preemption");
}

static void assert_strict_view_teardown_order(bool expect_unsub, bool expect_pump, bool expect_act_end,
                                              bool expect_high_after)
{
    const int i_unsub = vt_first(VT_UNSUB_14);
    const int i_pump = vt_first(VT_PUMP_STOP);
    const int i_media = vt_first(VT_MEDIA_STOP);
    const int i_idle = vt_first(VT_RTC_IDLE);
    const int i_end = vt_first(VT_VIEW_ACTIVITY_END);
    const int i_high = vt_first(VT_HIGH_ACTIVITY_BEGIN);

    if (expect_unsub) assert(i_unsub >= 0);
    else assert(i_unsub == -1);
    if (expect_pump) assert(i_pump >= 0);
    else assert(i_pump == -1);
    assert(i_media >= 0 && i_idle >= 0);
    if (expect_unsub && expect_pump) assert(i_unsub < i_pump);
    if (expect_unsub) assert(i_unsub < i_media);
    if (expect_pump) assert(i_pump < i_media);
    assert(i_media < i_idle);
    if (expect_act_end) {
        assert(i_end >= 0 && i_idle < i_end);
        if (expect_high_after) assert(i_high >= 0 && i_end < i_high);
    }
}

/* An ended call keeps who it was with and why it ended, not the marks of a live one. */
static void test_ended_call_drops_live_marks(void)
{
    boot_env(5000U, 5000U);
    const xiaotai_cloud_service_call_signal ring = {.online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "live-marks", .caller_id = "peer"};
    assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
    settle();
    const uint64_t gen = snap_now().call.generation;
    view_post(XIAOTAI_UI_ANSWER, gen);
    xiaotai_ui_snapshot_t s = wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000U);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING);
    assert(s.call.previous_released && s.call.cloud_connected && s.call.media_ready);
    view_post(XIAOTAI_UI_HANGUP, gen);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.generation == gen);
    assert(!s.call.previous_released && !s.call.cloud_connected && !s.call.media_ready && !s.call.ringing);
    assert(s.call.incoming && !strcmp(s.call.peer, "peer") && s.call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    puts("  [pass] ended_call_drops_live_marks");
}

static void test_p1_4_strict_teardown_order(void)
{
    /* 4a. Normal VIEW_CLOSE: unsub_14 < pump_stop < media_stop < rtc_idle < activity_end. */
    boot_env(300, 300);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    vt_reset();
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(true, true, true, false);

    /* 4b. Subscribe-14 failure rollback: no pump, media_stop < rtc_idle < activity_end. */
    boot_env(300, 300);
    vt_reset();
    g_cloud.rtc_sub_audio_err = XIAOTAI_FAIL;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(false, false, true, false);

    /* 4c. Preemption revocation (AI_START, ROOM_JOIN, ANSWER): strict 5-step order before new activity_begin. */
    boot_env(500, 500);
    g_cloud.auto_ai_handshake = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    vt_reset();
    view_post(XIAOTAI_UI_AI_START, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert_strict_view_teardown_order(true, true, true, true);
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);

    boot_env(500, 500);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .id = "room-p1-4-r", .code = "334455", .version = 1, .assigned = true,
    };
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    vt_reset();
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE &&
           snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    assert_strict_view_teardown_order(true, true, true, true);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);

    boot_env(500, 500);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const xiaotai_cloud_service_call_signal call_in = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-p1-4", .caller_id = "peer-p1-4", .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&call_in) == XIAOTAI_OK);
    settle();
    vt_reset();
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert_strict_view_teardown_order(true, true, true, true);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);

    /* 4d. Re-entrant cancel during pump_start (end_in_pump): unsub_14 < pump_stop < media_stop < rtc_idle < activity_end. */
    boot_env(300, 300);
    vt_reset();
    g_media.check_view = true;
    g_media.end_in_pump = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(true, true, true, false);

    /* 4e. Re-entrant revocation during media.start & mid-subscribe: unsub_14/media_stop < rtc_idle. */
    boot_env(300, 300);
    vt_reset();
    g_media.check_view = true;
    g_media.revoke_in_start = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(false, false, false, false);

    boot_env(300, 300);
    vt_reset();
    g_cloud.revoke_in_sub_audio = true;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert_strict_view_teardown_order(true, false, false, false);

    /* 4f. BUSY RTC_IDLE drain on VIEW_CLOSE: activity_end MUST wait until second RTC_IDLE completes. */
    boot_env(300, 300);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    vt_reset();
    g_cloud.busy_once = true;
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    xiaotai_delay_ms(220U);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    const int i_idle0 = vt_find_nth(VT_RTC_IDLE, 0U);
    const int i_idle1 = vt_find_nth(VT_RTC_IDLE, 1U);
    const int i_end = vt_first(VT_VIEW_ACTIVITY_END);
    assert(vt_first(VT_UNSUB_14) < vt_first(VT_PUMP_STOP));
    assert(vt_first(VT_PUMP_STOP) < vt_first(VT_MEDIA_STOP));
    assert(vt_first(VT_MEDIA_STOP) < i_idle0 && i_idle0 < i_idle1 && i_idle1 < i_end);
    puts("  [pass] p1_4_strict_teardown_order");
}

static void test_p0_answer_preempt_view_busy_hangup(void)
{
    /* P0-a: ANSWER preempts active view -> first RTC_IDLE returns BUSY ->
     * immediate HANGUP before 80ms retry calls recheck_draining_rtc_owner() (returns OK) ->
     * view MUST finish teardown and release activity (NEVER permanently wedged). */
    boot_env(500, 500);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    const uint64_t view_rtc = g_cloud.last_rtc_gen;
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    const xiaotai_cloud_service_call_signal call_in = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-p0-hangup", .caller_id = "peer-p0", .video = false,
    };
    assert(xiaotai_live_feed_call_signal(&call_in) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t call_gen = snap_now().call.generation;

    g_cloud.busy_once = true;
    view_post(XIAOTAI_UI_ANSWER, call_gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);
    assert(g_cloud.rtc_idle_calls == 1U);

    /* Immediately HANGUP before 80ms drain timer fires (call_rtc_gen is still 0). */
    view_post(XIAOTAI_UI_HANGUP, call_gen);
    /* Also feed a late RTC_CLOSED for the view generation. */
    const xiaotai_cloud_service_rtc_event late_closed = {
        .generation = view_rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&late_closed) == XIAOTAI_OK);
    xiaotai_delay_ms(120U);
    settle();

    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(xiaotai_lease_idle());

    /* Must be able to reopen view AND answer a new call cleanly afterwards. */
    g_cloud.busy_once = false;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    /* P0-b: Same race with PEER_CANCEL during ANSWERING while view_waiting_drain. */
    boot_env(500, 500);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    const uint64_t view_rtc2 = g_cloud.last_rtc_gen;
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(xiaotai_live_feed_call_signal(&call_in) == XIAOTAI_OK);
    settle();
    const uint64_t call_gen2 = snap_now().call.generation;
    g_cloud.busy_once = true;
    view_post(XIAOTAI_UI_ANSWER, call_gen2);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);

    const xiaotai_cloud_service_call_signal peer_cancel = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL,
        .room_id = "room-p0-hangup", .caller_id = "peer-p0",
    };
    assert(xiaotai_live_feed_call_signal(&peer_cancel) == XIAOTAI_OK);
    const xiaotai_cloud_service_rtc_event late_closed2 = {
        .generation = view_rtc2, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&late_closed2) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(xiaotai_lease_idle());
    puts("  [pass] p0_answer_preempt_view_busy_hangup");
}

/* Who ended a connected call: the peer, or a link that failed under it. */
static void test_call_end_names_the_side(void)
{
    static const struct { xiaotai_err_t result; uint8_t reason; } k_ends[] = {
        {XIAOTAI_OK, XIAOTAI_UI_PEER_HANGUP},
        {XIAOTAI_FAIL, XIAOTAI_UI_CLOUD_FAILED},
        {XIAOTAI_ERR_TIMEOUT, XIAOTAI_UI_CLOUD_FAILED},
    };
    for (unsigned i = 0U; i < sizeof k_ends / sizeof k_ends[0]; ++i) {
        boot_env(5000U, 5000U);
        const xiaotai_cloud_service_call_signal ring = {.online_generation = 1U,
            .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "end-side", .caller_id = "peer"};
        assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
        settle();
        const uint64_t gen = snap_now().call.generation;
        view_post(XIAOTAI_UI_ANSWER, gen);
        assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);
        const xiaotai_cloud_service_rtc_event ev = {.generation = g_cloud.last_rtc_gen,
            .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = k_ends[i].result};
        assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
        settle();
        const xiaotai_ui_snapshot_t s = snap_now();
        assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.generation == gen);
        assert(s.call.end_reason == k_ends[i].reason);
    }
    /* A normal close before the call connected is still a failed connection. */
    boot_env(5000U, 5000U);
    g_cloud.auto_rtc_connect = false;
    const xiaotai_cloud_service_call_signal ring = {.online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "end-early", .caller_id = "peer"};
    assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
    settle();
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    const xiaotai_cloud_service_rtc_event early = {.generation = g_cloud.last_rtc_gen,
        .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK};
    assert(xiaotai_live_feed_rtc_event(&early) == XIAOTAI_OK);
    settle();
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_CLOUD_FAILED && !s.call.talking_s);
    puts("  [pass] call_end_names_the_side");
}

static void test_rel_a_closed_preempt_replay_busy(void)
{
    /* When RTC_CLOSED arrives while backend is still transiently BUSY, preemption
     * replay MUST defer via bounded drain retry instead of dropping the handover. */
    boot_env(500, 500);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .id = "room-rel-a", .code = "556677", .version = 1, .assigned = true,
    };
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    const uint64_t view_rtc = g_cloud.last_rtc_gen;
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);

    /* Backend returns BUSY on both RTC_IDLE and rtc_start while view RTC is finishing. */
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    g_cloud.rtc_start_err = XIAOTAI_ERR_BUSY;
    const xiaotai_ui_request_t join_req = make_req(XIAOTAI_UI_ROOM_JOIN, 0);
    assert(xiaotai_ui_post(&join_req) == XIAOTAI_OK);
    settle();
    assert(g_cloud.rtc_idle_calls >= 1U);

    /* Inject RTC_CLOSED while backend is STILL transiently BUSY. */
    const xiaotai_cloud_service_rtc_event closed_ev = {
        .generation = view_rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED, .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&closed_ev) == XIAOTAI_OK);
    settle();

    /* Release transient BUSY: drain retry must replay ROOM_JOIN cleanly without dropping it. */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    g_cloud.rtc_start_err = XIAOTAI_OK;
    const int64_t dl = xiaotai_time_us() + 1000000LL;
    while (snap_now().room.state != XIAOTAI_UI_SESSION_CONNECTING && xiaotai_time_us() < dl) {
        xiaotai_delay_ms(10U);
    }
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    puts("  [pass] rel_a_closed_preempt_replay_busy");
}

static void test_owner_post_deadline(void)
{
    boot_env(500, 500);
    settle();
    refuse_posts = 1000;
    post_attempts = 0;
    const int64_t start = xiaotai_time_us();
    assert(live_sess_post_until(on_settled, NULL, start + 90000, NULL, NULL) == XIAOTAI_ERR_TIMEOUT);
    const int64_t elapsed = xiaotai_time_us() - start;
    assert(elapsed >= 90000 && elapsed < 1000000);
    assert(post_attempts && post_attempts < 12);
    assert(!xiaotai_signal_take(&s_settled, 0));
    refuse_posts = 1;
    assert(!live_sess_post_until(on_settled, NULL, 0, NULL, NULL));
    assert(xiaotai_signal_take(&s_settled, 1000));
}

static void test_rel_b_view_io_done_queue_full_delivery(void)
{
    /* Even when xiaotai_run from ai_io_worker fails continuously (queue saturated),
     * persistent completion flags + owner watchdog MUST deliver both subscribe and
     * unsubscribe completions without ever stalling view in CONNECTING or closing. */
    boot_env(500, 500);
    s_test_main_tid = pthread_self();
    atomic_store(&s_fail_worker_run, true);

    const xiaotai_ui_request_t open_req = make_req(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(xiaotai_ui_post(&open_req) == XIAOTAI_OK);
    const int64_t dl_open = xiaotai_time_us() + 1200000LL;
    while (snap_now().view.state != XIAOTAI_UI_SESSION_ACTIVE && xiaotai_time_us() < dl_open) {
        xiaotai_delay_ms(10U);
    }
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(g_cloud.rtc_sub_audio_calls == 1U && g_cloud.last_sub_audio_stream == 14U && g_cloud.last_sub_audio_on);

    const xiaotai_ui_request_t close_req = make_req(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(xiaotai_ui_post(&close_req) == XIAOTAI_OK);
    const int64_t dl_close = xiaotai_time_us() + 1200000LL;
    while ((snap_now().view.state != XIAOTAI_UI_SESSION_IDLE || !xiaotai_lease_idle()) &&
           xiaotai_time_us() < dl_close) {
        xiaotai_delay_ms(10U);
    }
    atomic_store(&s_fail_worker_run, false);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_cloud.rtc_sub_audio_calls == 2U && g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    puts("  [pass] rel_b_view_io_done_queue_full_delivery");
}

/* The length of the last call stays readable until the next call starts. */
static void test_call_length_after_hangup(void)
{
    boot_env(5000U, 5000U);
    xiaotai_cloud_service_call_signal ring = {.online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "length-1", .caller_id = "peer"};
    assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
    settle();
    const uint64_t gen = snap_now().call.generation;
    view_post(XIAOTAI_UI_ANSWER, gen);
    assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);
    const uint64_t before_tick = snap_now().revision;
    xiaotai_os_host_advance_us(65000000);
    const xiaotai_ui_snapshot_t tick = snap_now();
    assert(tick.call.talking_s >= 65U && tick.revision == before_tick + 1U);
    assert(snap_now().revision == tick.revision);
    view_post(XIAOTAI_UI_HANGUP, gen);
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.generation == gen);
    assert(s.call.talking_s >= 65U && s.call.talking_s < 75U);
    const uint32_t length = s.call.talking_s;
    xiaotai_ui_recent_call_t recent = {0}; /* the call list shows the same length */
    assert(xiaotai_ui_recent_call(s.recent_calls_revision, 0U, &recent) == XIAOTAI_OK && recent.duration_s == length);
    xiaotai_os_host_advance_us(5000000);
    assert(snap_now().call.talking_s == length);
    assert(snap_now().revision == s.revision);

    /* The next call starts from zero, and one that never connected has no length. */
    snprintf(ring.room_id, sizeof ring.room_id, "length-2");
    assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
    settle();
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_RINGING && s.call.talking_s == 0U);
    view_post(XIAOTAI_UI_REJECT, s.call.generation);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.talking_s == 0U);
    puts("  [pass] call_length_after_hangup");
}

static void test_p0_watchdog_reentrant_reset(void)
{
    /* Watchdog path (s_fail_worker_run) triggers flush_pending_view_io_owner() ->
     * start_pump_for_gen() -> synchronous VIEW_REENTRANT xiaotai_live_reset().
     * Must defer reset via s_view_depth > s_wire_depth instead of self-locking owner! */
    boot_env(500, 500);
    s_test_main_tid = pthread_self();
    atomic_store(&s_fail_worker_run, true);
    pause_at = VIEW_REENTRANT;

    const xiaotai_ui_request_t open_req = make_req(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(xiaotai_ui_post(&open_req) == XIAOTAI_OK);

    const int64_t dl = xiaotai_time_us() + 1500000LL;
    while ((g_cloud.rtc_idle_calls < 1U || g_media.stop_calls < 1U || g_asm.pump_stops < 1U ||
            !xiaotai_lease_idle()) &&
           xiaotai_time_us() < dl) {
        xiaotai_delay_ms(10U);
    }
    pause_at = VIEW_NONE;
    atomic_store(&s_fail_worker_run, false);
    settle();

    assert(xiaotai_lease_idle());
    assert(g_asm.pump_stops == 1U && g_media.stop_calls == 1U && g_cloud.rtc_idle_calls == 1U);
    assert(g_cloud.rtc_sub_audio_calls == 2U && g_cloud.last_sub_audio_stream == 14U && !g_cloud.last_sub_audio_on);
    puts("  [pass] p0_watchdog_reentrant_reset");
}
