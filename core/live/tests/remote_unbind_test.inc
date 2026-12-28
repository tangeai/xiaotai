// SPDX-License-Identifier: MIT
/* Reuse the live business fixture, its media counters and owner barriers. */
static void remote_unbind_owner(void *ctx)
{
    (void)ctx;
    assert(!xiaotai_live_set_online(false, 0));
    assert(!xiaotai_live_set_binding_expiry(NULL, XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND));
    assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_UNBOUND}));
}

static bool dial_result_queued(void)
{
    live_lock_acquire();
    const bool queued = g_live.ai.worker == AI_STOPPED && ai_result_pending(g_live.ai.target);
    live_lock_release();
    return queued;
}

static void test_unbind_during_dial(bool wechat)
{
    boot_env(5000, 5000);
    uint32_t *old = malloc(sizeof *old);
    assert(old);
    *old = 0xC10D5E55U;
    install_extensions(old);
    assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_BOUND}));
    assert(!xiaotai_signal_init(&view_entered));
    assert(!xiaotai_signal_init(&view_resume));
    assert(!xiaotai_signal_init(&g_ai313_owner_entered));
    assert(!xiaotai_signal_init(&g_ai313_owner_release));
    pause_at = wechat ? WX_DIAL : CALL_REQUEST;
    post_owner(wechat ? XIAOTAI_UI_WECHAT_AUDIO_DIAL : XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(xiaotai_signal_take(&view_entered, 1000));
    assert(!xiaotai_run(remote_unbind_owner, NULL));
    assert(!xiaotai_run(ai313_hold_owner_job, NULL));
    assert(xiaotai_signal_take(&g_ai313_owner_entered, 1000));
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());
    assert(xiaotai_live_wait_workers_idle(0) == XIAOTAI_ERR_BUSY);

    /* HTTP has succeeded but its completion is behind the owner barrier.
     * Neither this worker nor its queued result may cancel the old dial. */
    xiaotai_signal_give(&view_resume);
    assert(wait_until(dial_result_queued, 1000));
    assert(!g_cloud.call_cancel_calls && !wx_cancel_count);
    live_lock_acquire();
    assert(!g_sess.cancel_pending.attempt);
    live_lock_release();
    assert(xiaotai_live_wait_workers_idle(0) == XIAOTAI_ERR_BUSY);
    xiaotai_signal_give(&g_ai313_owner_release);
    settle();
    assert(!g_cloud.call_cancel_calls && !wx_cancel_count && !g_cloud.rtc_start_calls);

    xiaotai_live_set_cloud(NULL, NULL);
    assert(!xiaotai_live_wait_workers_idle(1000));
    free(old);
    xiaotai_live_cloud_ops_t next = k_fake_cloud_ops;
    next.voip_cancel = wx_cancel;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)&g_cloud, &next);
    assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_BOUND}));
    assert(!xiaotai_live_set_online(true, 2));
    settle();
    assert(!g_cloud.call_cancel_calls && !wx_cancel_count && !g_cloud.rtc_start_calls);
    pause_at = VIEW_NONE;
    xiaotai_signal_deinit(&view_entered);
    xiaotai_signal_deinit(&view_resume);
    xiaotai_signal_deinit(&g_ai313_owner_entered);
    xiaotai_signal_deinit(&g_ai313_owner_release);
}

static void test_remote_unbind(void)
{
    enum { DEVICE, WECHAT, AI, ROOM, VIEW };
    for (unsigned scene = DEVICE; scene <= VIEW; ++scene) {
        boot_env(5000, 5000);
        install_extensions(&g_cloud);
        assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_BOUND}));
        xiaotai_ui_settings_view_t prefs;
        assert(!xiaotai_ui_settings_view(snap_now().settings_revision, &prefs));
        prefs.auto_sleep_s = 120;
        prefs.volume_percent = 41;
        prefs.mic_sensitivity = 4;
        prefs.home_emotion = 9;
        assert(!xiaotai_live_set_settings(&prefs));
        ring_device(1, "old-history");
        view_post(XIAOTAI_UI_REJECT, snap_now().call.generation);
        const xiaotai_ui_snapshot_t before = snap_now();
        assert(before.recent_calls_count && before.device_count && before.wechat_count);
        if (scene == DEVICE) {
            ring_device(1, "old-call");
            view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
            assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        } else if (scene == WECHAT) {
            view_post(XIAOTAI_UI_WECHAT_AUDIO_DIAL, before.contacts_generation);
            wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17);
            feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
            assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        } else if (scene == AI) {
            view_post(XIAOTAI_UI_AI_START, 0);
            assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
            caption_piece(g_cloud.last_rtc_gen, "private", "happy", false);
            assert(snap_now().ai_text[0]);
        } else if (scene == ROOM) {
            g_cloud.assigned_room = (xiaotai_cloud_service_room){
                .id = "old-room", .code = "111111", .assigned = true, .version = 9};
            view_post(XIAOTAI_UI_ROOM_JOIN, 0);
            join_ack();
            assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
        } else {
            g_cloud.auto_rtc_connect = false;
            g_media.preferred = XIAOTAI_VIDEO_H264;
            assert(!xiaotai_live_set_online(true, 1));
            settle();
            assert(g_cloud.last_rtc_mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN);
            view_connected(g_cloud.last_rtc_gen);
            assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
            g_cloud.auto_rtc_connect = true;
            g_media.preferred = XIAOTAI_VIDEO_OFF;
        }
        const unsigned stops = g_media.stop_calls;
        assert(!xiaotai_lease_idle());
        atomic_store(&held_audio_gen, 0);
        const uint64_t revoked = g_cloud.last_rtc_gen;
        atomic_store(&check_revoked, revoked);
        assert(!xiaotai_run(remote_unbind_owner, NULL));
        settle();
        assert(!atomic_load(&check_revoked));
        assert(revoked && atomic_load(&held_audio_gen) == revoked);
        xiaotai_ui_snapshot_t s = snap_now();
        assert(s.binding.state == XIAOTAI_UI_UNBOUND && s.bind_reason == 6);
        assert(!s.online && !s.device_count && !s.wechat_count && !s.room_code[0] && !s.recent_calls_count);
        assert(!s.ai_text[0] && !s.call.peer[0] && !s.ai.state && !s.room.state && !s.view.state && !s.call.state);
        assert(!(s.actions & (UINT64_C(1) << XIAOTAI_UI_AI_START)) && s.volume_percent == before.volume_percent);
        assert(g_media.stop_calls > stops && xiaotai_lease_idle());
        assert(!wx_cancel_count);
        assert(xiaotai_live_set_online(true, 1) == XIAOTAI_ERR_INVALID_STATE);
        assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_BOUND}));
        assert(!xiaotai_live_set_online(true, 2));
        s = snap_now();
        assert(!s.recent_calls_count && !s.ai_text[0] && !s.room_code[0] && !s.device_count && !s.wechat_count);
        xiaotai_ui_settings_view_t kept;
        assert(!xiaotai_ui_settings_view(s.settings_revision, &kept));
        assert(kept.auto_sleep_s == 120 && kept.volume_percent == 41 &&
               kept.mic_sensitivity == 4 && kept.home_emotion == 9);
        xiaotai_ui_recent_call_t row;
        assert(xiaotai_ui_recent_call(before.recent_calls_revision, 0, &row) == XIAOTAI_ERR_INVALID_STATE);
        view_post(XIAOTAI_UI_AI_START, 0);
        assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
        view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    }
}
