// SPDX-License-Identifier: MIT
/* Only the framework owner advances virtual time. Worker waits and test
 * watchdogs keep their monotonic host clock. Each boot owns a fresh thread. */
static _Thread_local int64_t ring_now_us;
int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    return ring_now_us ? ring_now_us : __real_xiaotai_time_us();
}

static void ring_advance_owner(void *ctx)
{
    if (!ring_now_us) ring_now_us = __real_xiaotai_time_us();
    ring_now_us += (int64_t)(uintptr_t)ctx * 1000;
}

static void ring_run(void (*fn)(void *), uint64_t arg)
{
    const xiaotai_err_t rc = xiaotai_run(fn, (void *)(uintptr_t)arg);
    assert(rc == XIAOTAI_OK);
    settle();
}

static void ring_kept_ai(uint64_t rtc)
{
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_cloud.last_rtc_gen == rtc);
    assert(!g_media.stop_calls && !g_asm.pump_stops && !g_cloud.rtc_idle_calls);
    assert(!call_resources && !wx_accesses && g_cloud.rtc_start_calls == 1);
}

static uint64_t ring_start_ai(const xiaotai_product_policy_t *policy)
{
    policy_boot(policy, false);
    call_resources = 0;
    wx_accesses = 0;
    const uint64_t rtc = ai313_start_active_ai();
    ring_run(ring_advance_owner, 0);
    return rtc;
}

static void ring_timeout_case(const xiaotai_product_policy_t *policy, unsigned timeout_ms)
{
    const uint64_t rtc = ring_start_ai(policy);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 41);
    const uint64_t mix = tone;
    assert(mix && mixed_into == rtc);
    ring_run(ring_advance_owner, timeout_ms - 1U);
    xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call_is_wechat && s.call.state == XIAOTAI_UI_CALL_RINGING && !s.call.video);
    assert(tone == mix && mixed_into == rtc);
    ring_kept_ai(rtc);
    ring_run(ring_advance_owner, 1);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_RING_TIMEOUT);
    assert(!tone && !mixed_into);
    ring_kept_ai(rtc);
    view_post(XIAOTAI_UI_AI_STOP, s.ai.generation);
}

static void ring_cancel_case(const xiaotai_product_policy_t *policy)
{
    const uint64_t rtc = ring_start_ai(policy);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 42);
    xiaotai_ui_snapshot_t s = snap_now();
    const uint64_t old = s.call.generation;
    const uint64_t first = tone;
    const unsigned rejected = wx_reject_count;
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 42);
    s = snap_now();
    assert(!s.call.busy_rejects && wx_reject_count == rejected && tone == first);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 43);
    s = snap_now();
    assert(s.call.second_reason == XIAOTAI_UI_BUSY_REJECT && wx_reject_count == rejected + 1U);
    assert(s.call.generation == old && first && tone == first && mixed_into == rtc);
    view_post(XIAOTAI_UI_REJECT, old);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && !tone && !mixed_into);
    assert(wx_reject_count == rejected + 2U);
    ring_kept_ai(rtc);

    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 44);
    const uint64_t next = tone;
    ring_run(live_call_on_ring_timeout, old);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED, 0, 42);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_RINGING && s.call.generation != old);
    assert(next > first && tone == next && mixed_into == rtc);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED, 0, 44);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_PEER_CANCEL);
    assert(!tone && !mixed_into);
    ring_kept_ai(rtc);
    view_post(XIAOTAI_UI_AI_STOP, s.ai.generation);
}

static const uint32_t audio_mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK;

static void ring_check_leases_owner(void *ctx)
{
    const bool waiting = ctx != NULL;
    live_lock_acquire();
    const xiaotai_lease_key_t fg = g_live.fg_lease.key;
    const xiaotai_lease_key_t call = g_live.call.lease.key;
    const bool active = g_live.fg_lease.active;
    live_lock_release();
    xiaotai_lease_snapshot_t snap = {0};
    xiaotai_err_t rc = xiaotai_lease_snapshot(call, &snap);
    assert(rc == XIAOTAI_OK && active == waiting);
    if (waiting) {
        assert(!snap.held && snap.pending == audio_mask);
        rc = xiaotai_lease_snapshot(fg, &snap);
        assert(rc == XIAOTAI_OK && snap.held == audio_mask && snap.returning == audio_mask);
    } else {
        assert(!snap.pending && snap.held == audio_mask);
    }
}

static void ring_handoff_case(const xiaotai_product_policy_t *policy, bool fail)
{
    const uint64_t rtc = ring_start_ai(policy);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 45);
    const uint64_t gen = snap_now().call.generation;
    assert(tone && mixed_into == rtc);
    ring_kept_ai(rtc);
    g_cloud.rtc_idle_err = fail ? XIAOTAI_FAIL : XIAOTAI_ERR_BUSY;
    view_post(XIAOTAI_UI_ANSWER, gen);
    xiaotai_ui_snapshot_t s = snap_now();
    assert(!tone && !mixed_into && g_cloud.rtc_idle_calls && call_resources == audio_mask);
    assert(!wx_accesses && g_cloud.rtc_start_calls == 1);
    if (fail) {
        assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_HANDOVER_FAILED);
    } else {
        assert(s.call.state == XIAOTAI_UI_CALL_ANSWERING && !s.call.previous_released);
        ring_run(ring_check_leases_owner, 1);
        xiaotai_cloud_service_rtc_event closed = {.state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED, .generation = rtc + 77};
        xiaotai_err_t rc = xiaotai_live_feed_rtc_event(&closed);
        assert(rc == XIAOTAI_OK);
        settle();
        s = snap_now();
        assert(s.call.state == XIAOTAI_UI_CALL_ANSWERING && !s.call.previous_released);
        assert(!wx_accesses && g_cloud.rtc_start_calls == 1);
        ring_run(ring_check_leases_owner, 1);
        g_cloud.rtc_idle_err = XIAOTAI_OK;
        closed.generation = rtc;
        rc = xiaotai_live_feed_rtc_event(&closed);
        assert(rc == XIAOTAI_OK);
        settle();
        s = snap_now();
        assert(s.call.state == XIAOTAI_UI_CALL_CONNECTING && s.call.previous_released);
        ring_run(ring_check_leases_owner, 0);
        assert(wx_accesses == 1 && g_cloud.rtc_start_calls == 2 && g_cloud.last_rtc_gen != rtc);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        s = snap_now();
        assert(s.call.state == XIAOTAI_UI_CALL_TALKING && !s.call.video && s.call_is_wechat);
        view_post(XIAOTAI_UI_HANGUP, gen);
        s = snap_now();
        assert(s.call.state == XIAOTAI_UI_CALL_IDLE);
    }
    const bool idle = xiaotai_lease_idle();
    assert(idle);
}

/* The media provider rounds one level. Replies, snapshots and preferences
 * must all use the effective output, even when the previous UI view is stale. */
static unsigned output_requests, output_saves, output_reads;

static xiaotai_media_status_t fail_readback(unsigned *volume, bool *muted)
{
    if (++output_reads == 2) return XIAOTAI_MEDIA_IO;
    return fm_get_output(volume, muted);
}

static xiaotai_media_status_t ring_set_output(unsigned volume, bool muted)
{
    assert(xiaotai_on_owner());
    ++output_requests;
    return fm_set_output(volume == 43 ? 40 : volume, muted);
}

static xiaotai_err_t ring_save_output(xiaotai_ui_setting_key_t key, uint16_t value, void *ctx)
{
    (void)ctx;
    assert(xiaotai_on_owner());
    if (key == XIAOTAI_UI_SETTING_VOLUME) assert(value == g_media.volume);
    else assert(key == XIAOTAI_UI_SETTING_SPEAKER_ENABLED && value == !g_media.muted);
    ++output_saves;
    return XIAOTAI_OK;
}

static void check_sound_error(uint64_t rtc, const char *command, const char *code)
{
    const unsigned sent = g_cloud.rtc_cmd_calls, saves = output_saves;
    const xiaotai_ui_snapshot_t before = snap_now();
    feed_ai(rtc, command);
    settle();
    const char *reply = g_cloud.last_cmd_payload;
    assert(g_cloud.rtc_cmd_calls == sent + 1 && strstr(reply, "\"id\":9"));
    assert(strstr(reply, "\"error\"") && strstr(reply, code) && strstr(reply, "\"ok\":false"));
    assert(!strstr(reply, "\"result\"") && !strstr(reply, "\"ok\":true"));
    assert(output_saves == saves && snap_now().settings_revision == before.settings_revision);
}

static void ring_sound_case(void)
{
    static const xiaotai_product_policy_t denied = {
        .interaction.voice = {.forbidden_intents_mask = XIAOTAI_VOICE_INTENT_VOLUME,
                              .custom_skills_passthrough = true},
    };
    const char *mute = "{\"id\":9,\"method\":\"mute\"}";
    uint64_t rtc = ring_start_ai(&denied);
    check_sound_error(rtc, mute, "\"code\":-32003");
    assert(!g_media.muted);
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);

    rtc = ring_start_ai(&care);
    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.set_output = ring_set_output;
    xiaotai_live_set_media(&media);
    const xiaotai_live_system_hooks_t hooks = {.on_setting_changed = ring_save_output};
    xiaotai_live_set_system_hooks(&hooks);
    const unsigned sent = g_cloud.rtc_cmd_calls;
    feed_ai(rtc - 1, mute);
    feed_ai(rtc, "{\"method\":\"caption\",\"params\":{\"caption_type\":0,\"text\":\"静音，音量调到零\",\"is_final\":true}}");
    feed_ai(rtc, "{\"method\":\"caption\",\"params\":{\"caption_type\":1,\"text\":\"mute set_volume\"}}");
    feed_ai(rtc, "{\"method\":\"round_end\"}");
    settle();
    assert(!output_requests && !output_saves && g_cloud.rtc_cmd_calls == sent);

    const char *invalid[] = {
        "{\"id\":9,\"method\":\"set_volume\",\"params\":{\"volume\":101}}",
        "{\"id\":9,\"method\":\"set_mute\",\"params\":{\"muted\":1}}",
        "{\"id\":9,\"method\":\"set_volume\"}",
        "{\"id\":9,\"method\":\"unmute\",\"params\":{\"muted\":true}}",
    };
    for (size_t i = 0; i < sizeof invalid / sizeof *invalid; ++i)
        check_sound_error(rtc, invalid[i], "\"code\":-32602");
    assert(!output_requests);

    assert(!fm_set_output(67, false));
    const struct {
        const char *command;
        unsigned volume;
        bool muted;
    } cases[] = {
        {mute, 67, true},
        {"{\"id\":9,\"method\":\"tools/call\",\"params\":{\"name\":\"set_volume\",\"arguments\":{\"volume\":43}}}", 40, true},
        {"{\"id\":9,\"method\":\"unmute\"}", 40, false},
        {"{\"id\":9,\"method\":\"set_mute\",\"params\":{\"muted\":true}}", 40, true},
        {"{\"id\":9,\"method\":\"set_mute\",\"params\":{\"muted\":false}}", 40, false},
        {"{\"id\":9,\"method\":\"volume\",\"params\":{\"volume\":0}}", 0, false},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const unsigned before = g_cloud.rtc_cmd_calls;
        feed_ai(rtc, cases[i].command);
        settle();
        const xiaotai_ui_snapshot_t snap = snap_now();
        assert(output_requests == i + 1 && output_saves == 2 * (i + 1));
        assert(g_media.volume == cases[i].volume && g_media.muted == cases[i].muted);
        assert(snap.volume_percent == g_media.volume && snap.muted == g_media.muted);
        const char *reply = g_cloud.last_cmd_payload;
        char level[24];
        snprintf(level, sizeof level, "\"volume\":%u", cases[i].volume);
        assert(g_cloud.rtc_cmd_calls == before + 1 && strstr(reply, "\"id\":9"));
        assert(strstr(reply, "\"result\"") && strstr(reply, "\"ok\":true") && !strstr(reply, "\"error\""));
        assert(strstr(reply, level) && strstr(reply, cases[i].muted ? "\"muted\":true" : "\"muted\":false"));
    }
    media.set_output = reject_output;
    xiaotai_live_set_media(&media);
    rejected_outputs = 0;
    check_sound_error(rtc, mute, "\"code\":-32012");
    assert(rejected_outputs == 1 && !g_media.muted);
    media.set_output = ring_set_output;
    media.get_output = fail_readback;
    xiaotai_live_set_media(&media);
    check_sound_error(rtc, mute, "\"code\":-32012");
    assert(output_reads == 2 && g_media.muted);
    ring_kept_ai(rtc);
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
}

static void test_policy_ai_ring(void)
{
    static const xiaotai_product_policy_t manual = {
        .call_policy = {.has_ring_timeout_s = true, .ring_timeout_s = 45},
    };
    ring_sound_case();
    ring_timeout_case(&companion, 30000);
    ring_timeout_case(&manual, 45000);
    ring_cancel_case(&manual);
    ring_handoff_case(&manual, true);
    ring_handoff_case(&manual, false);
}
