// SPDX-License-Identifier: MIT

static void test_handshake_abort(void)
{
    for (int i = 0; i < 7; ++i) {
        boot_env(500, 120);
        view_post(XIAOTAI_UI_ROOM_JOIN, 0);
        uint64_t rtc = g_cloud.last_rtc_gen;
        assert(!g_media.prepare_calls && snap_now().room.state == XIAOTAI_UI_SESSION_CONNECTING);
        if (i == 6) {
            join_ack();
            view_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
            feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT, 2, XIAOTAI_ERR_INVALID_RESPONSE, NULL);
            assert(!snap_now().ptt);
        }
        if (i == 0) feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT, 1, XIAOTAI_ERR_INVALID_RESPONSE, NULL);
        if (i == 1) view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
        if (i == 2) {
            xiaotai_cloud_service_rtc_event closed = {.generation = rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED};
            assert(!xiaotai_live_feed_rtc_event(&closed));
        }
        if (i == 3) xiaotai_delay_ms(200);
        if (i == 4) {
            xiaotai_live_reset();
            assert(g_cloud.rtc_idle_calls == 1 && xiaotai_lease_idle());
            continue;
        }
        if (i == 5) {
            const xiaotai_cloud_service_call_signal ring = {.online_generation = 1,
                .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "incoming", .caller_id = "peer"};
            assert(!xiaotai_live_feed_call_signal(&ring));
            settle();
            view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
            assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
            view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
        }
        settle();
        assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
        assert(g_cloud.room_leave_calls == 1 && g_cloud.rtc_idle_calls >= 1);
    }
    for (int i = 0; i < 3; ++i) {
        boot_env(i ? 1000 : 100, 500);
        const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
        assert(!xiaotai_live_set_contacts(&peer, 1));
        settle();
        view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        uint64_t gen = snap_now().call.generation;
        if (!i) {
            assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_IDLE, 1000).call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT);
            settle();
            assert(!g_cloud.rtc_sub_audio_calls && xiaotai_lease_idle());
        } else {
            xiaotai_cloud_service_call_signal sig = {.online_generation = 1,
                .kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED, .room_id = "out-room-1"};
            assert(!xiaotai_live_feed_call_signal(&sig));
            assert(!xiaotai_live_feed_call_signal(&sig));
            feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "wrong");
            assert(!g_cloud.rtc_sub_audio_calls);
            if (i == 2) {
                const xiaotai_cloud_service_rtc_event closed = {.generation = g_cloud.last_rtc_gen,
                    .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED};
                assert(!xiaotai_live_feed_rtc_event(&closed));
                settle();
                assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());
            } else {
                assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000).call.state == XIAOTAI_UI_CALL_TALKING);
                assert(g_cloud.rtc_sub_audio_calls == 1);
                view_post(XIAOTAI_UI_HANGUP, gen);
            }
        }
    }
}

static void test_device_answer(bool mqtt)
{
    boot_env(150, 900);
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    assert(!xiaotai_live_set_contacts(&peer, 1));
    settle();
    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    uint64_t rtc = g_cloud.last_rtc_gen;
    feed_signal(rtc + 1, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_ERR_INVALID_RESPONSE, "out-room-1");
    feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "wrong");
    if (mqtt) {
        const xiaotai_cloud_service_call_signal answer = {.online_generation = 1,
            .kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED, .room_id = "out-room-1"};
        assert(!xiaotai_live_feed_call_signal(&answer));
        settle();
        xiaotai_delay_ms(200);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
        view_connected(rtc);
        assert(!g_cloud.rtc_sub_audio_calls);
    } else {
        view_connected(rtc);
        assert(!g_cloud.rtc_sub_audio_calls);
    }
    feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_cloud.rtc_sub_audio_calls == 1);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
}

static void test_video_modes(void)
{
    static const struct {
        bool incoming, video;
        xiaotai_media_status_t prepare, start;
    } cases[] = {
        {false, true, XIAOTAI_MEDIA_OK, XIAOTAI_MEDIA_OK},
        {false, false, XIAOTAI_MEDIA_OK, XIAOTAI_MEDIA_OK},
        {true, true, XIAOTAI_MEDIA_OK, XIAOTAI_MEDIA_OK},
        {true, false, XIAOTAI_MEDIA_OK, XIAOTAI_MEDIA_OK},
        {false, true, XIAOTAI_MEDIA_NO_MEMORY, XIAOTAI_MEDIA_OK},
        {false, true, XIAOTAI_MEDIA_OK, XIAOTAI_MEDIA_IO},
    };
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        memset(&g_live_asm, 0, sizeof g_live_asm);
        boot_with_pump(500, 500, &pump);
        const bool video = cases[i].video;
        g_media.preferred = video ? XIAOTAI_VIDEO_MJPEG : XIAOTAI_VIDEO_OFF;
        g_media.prepare_status = cases[i].prepare;
        g_media.start_status = cases[i].start;
        call_resources = 0;
        if (cases[i].incoming) {
            g_cloud.auto_rtc_connect = false;
            const xiaotai_cloud_service_call_signal sig = {
                .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
                .video = false, .room_id = "room", .caller_id = "peer"};
            assert(!xiaotai_live_feed_call_signal(&sig));
            settle();
            view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
            assert(!g_media.prepare_calls && !g_cloud.rtc_sub_audio_calls && !g_live_asm.pump_starts);
            view_connected(g_cloud.last_rtc_gen);
        } else {
            const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
            assert(!xiaotai_live_set_contacts(&peer, 1));
            settle();
            g_cloud.auto_rtc_connect = false;
            view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
            assert(!g_cloud.last_dial_video && !snap_now().call.video);
            g_media.preferred = XIAOTAI_VIDEO_H264;
            view_connected(g_cloud.last_rtc_gen);
            xiaotai_cloud_service_call_signal answer = {.online_generation = 2,
                .kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED, .room_id = "out-room-1"};
            assert(!xiaotai_live_feed_call_signal(&answer));
            settle();
            assert(!g_media.prepare_calls);
            answer.online_generation = 1;
            assert(!xiaotai_live_feed_call_signal(&answer));
            feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
            assert(g_cloud.last_sub_audio_stream == 10 && g_cloud.last_sub_audio_on);
        }
        assert(call_resources && !(call_resources & XIAOTAI_RESOURCE_CAMERA));
        assert(g_media.prepare_calls == 1 && !g_media.prepared && !g_media.down);
        if (cases[i].prepare || cases[i].start) {
            assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && xiaotai_lease_idle());
            assert(!g_live_asm.pump_starts && g_cloud.rtc_idle_calls == 1);
        } else {
            assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && !snap_now().call.video);
            assert(g_cloud.rtc_sub_audio_calls == 1 && g_cloud.last_sub_audio_stream == 10);
            if (cases[i].incoming) assert(g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_CONFIRM_CALL);
            assert(g_live_asm.pump_starts == 1 && g_live_asm.last_audio_stream == 10);
            assert(g_live_asm.last_video_stream == 0);
            view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
        }
    }
    boot_env(500, 500);
    g_media.preferred = XIAOTAI_VIDEO_OFF;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(!g_cloud.rtc_start_calls && xiaotai_lease_idle() && !g_media.prepare_calls);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE);
    xiaotai_live_diagnostics_t d;
    xiaotai_live_get_diagnostics(&d);
    assert(d.media_failures == 1 && d.original_media_status == XIAOTAI_MEDIA_UNSUPPORTED);
}

static void test_view_closed(void)
{
    boot_env(300, 300);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    xiaotai_cloud_service_rtc_event ev = {.generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED};
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_media.stop_calls == 1 && g_asm.pump_stops == 1 && g_cloud.rtc_idle_calls == 1);

    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);
    ev.generation = g_cloud.last_rtc_gen;
    assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
    assert(g_media.stop_calls == 1 && g_asm.pump_stops == 1 && g_cloud.rtc_idle_calls == 2);
}

static void test_view_reset(enum view_pause point)
{
    pause_at = point;
    boot_env(300, 300);
    assert(xiaotai_signal_init(&view_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&view_resume) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&reset_entered) == XIAOTAI_OK);
    if (point == VIEW_ROLLBACK) g_asm.pump_start_err = XIAOTAI_FAIL;
    xiaotai_ui_request_t req = make_req(point == ROOM_HANDSHAKE ? XIAOTAI_UI_ROOM_JOIN : XIAOTAI_UI_VIEW_OPEN, 0);
    if (point == CALL_PREPARE) {
        const xiaotai_cloud_service_call_signal sig = {.online_generation = 1,
            .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "room", .caller_id = "peer"};
        assert(!xiaotai_live_feed_call_signal(&sig));
        settle();
        req = make_req(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    }
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&view_entered, 2000));
    atomic_store(&g_p0_3_reset_done, false);
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "view_reset", .entry = p0_3_reset_thread, .arg = &reset_entered,
        .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &task) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&reset_entered, 2000));
    xiaotai_delay_ms(30);
    const bool early = atomic_load(&g_p0_3_reset_done);
    xiaotai_signal_give(&view_resume);
    const int64_t deadline = xiaotai_time_us() + 2000000;
    while (!atomic_load(&g_p0_3_reset_done) && xiaotai_time_us() < deadline) xiaotai_delay_ms(1);
    assert(atomic_load(&g_p0_3_reset_done));
    settle();
    fprintf(stderr, "view reset %d early=%d media=%u pump=%u rtc=%u\n", point, early,
            g_media.stop_calls, g_asm.pump_stops, g_cloud.rtc_idle_calls);
    assert(!early && xiaotai_lease_idle());
    assert(g_media.stop_calls == (point != ROOM_HANDSHAKE) && g_cloud.rtc_idle_calls == 1);
    assert(g_asm.pump_stops == (point == VIEW_PUMP));
    xiaotai_signal_deinit(&reset_entered);
    xiaotai_signal_deinit(&view_entered);
    xiaotai_signal_deinit(&view_resume);
    pause_at = VIEW_NONE;
}

typedef struct {
    xiaotai_signal_t *entered;
    uint32_t *cloud_ctx;
} drain_reset_arg_t;

static void drain_reset_thread(void *arg)
{
    drain_reset_arg_t *a = (drain_reset_arg_t *)arg;
    xiaotai_signal_give(a->entered);
    xiaotai_live_reset();
    if (a->cloud_ctx) {
        *a->cloud_ctx = 0xDEADDEADU;
        free(a->cloud_ctx);
    }
    atomic_store(&g_p0_3_reset_done, true);
    xiaotai_task_exit();
}

static uint8_t wx_dir, sub_video;
static uint64_t wx_attempt, occupied_attempt, valid_invite;
static xiaotai_cloud_service_session *attempt_owner;
static unsigned cancel_busy, wx_calls;
static atomic_uint wx_cancel_count;
static atomic_uint wx_reject_count, wx_reject_reason, wx_accesses;
static unsigned reject_busy;
static atomic_uint rejected_refs;
static xiaotai_media_video_capabilities_t test_caps;

static xiaotai_media_status_t query_caps(xiaotai_media_video_capabilities_t *out)
{
    *out = test_caps;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_err_t wx_call(xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_voip_contact *c,
                             uint8_t dir, uint64_t attempt)
{
    assert(!xiaotai_on_owner());
    assert(cs && !strcmp(c->name, "First") && attempt);
    ++wx_calls;
    if (occupied_attempt) return XIAOTAI_ERR_BUSY;
    occupied_attempt = attempt;
    attempt_owner = cs;
    wx_dir = dir;
    wx_attempt = attempt;
    pause_view(WX_DIAL);
    if (pause_at == WX_DIAL) assert(*(uint32_t *)cs == 0xC10D5E55U);
    return XIAOTAI_OK;
}

static xiaotai_err_t wx_access(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_voip_ref ref,
                               xiaotai_cloud_service_access *access)
{
    ++wx_accesses;
    if (g_cloud.simulate_business_slot && atomic_load(&g_cloud.business_held)) return XIAOTAI_ERR_BUSY;
    if (!cs || !valid_invite || ref.opaque[1] != valid_invite) return XIAOTAI_ERR_INVALID_STATE;
    *access = (xiaotai_cloud_service_access){.ref = {{1, 99}}};
    return XIAOTAI_OK;
}

static xiaotai_err_t wx_cancel(xiaotai_cloud_service_session *cs, uint64_t attempt)
{
    assert(cs == attempt_owner && wx_attempt == attempt);
    if (atomic_load(&g_cloud.business_held)) return XIAOTAI_ERR_BUSY;
    if (cancel_busy) {
        --cancel_busy;
        return XIAOTAI_ERR_BUSY;
    }
    pause_view(WX_CANCEL);
    if (pause_at == WX_CANCEL) assert(*(uint32_t *)cs == 0xC10D5E55U);
    assert(occupied_attempt == attempt);
    occupied_attempt = 0;
    ++wx_cancel_count;
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_cloud_service_reject_invitation(
    xiaotai_cloud_service_session *cs, const xiaotai_cloud_service_reject_request *request)
{
    assert(!xiaotai_on_owner());
    assert(cs && request);
    const xiaotai_cloud_service_voip_ref ref = request->invitation;
    const xiaotai_cloud_service_voip_reason reason = request->reason;
    assert(ref.opaque[1] && (reason == XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED ||
                             reason == XIAOTAI_CLOUD_SERVICE_VOIP_BUSY));
    /* READY has not been consumed. Only RTC_IDLE frees this backend. */
    if (g_cloud.simulate_business_slot && atomic_load(&g_cloud.slot_occupied)) return XIAOTAI_ERR_BUSY;
    if (ref.opaque[1] == 25) assert((void *)cs == &g_cloud);
    if (reject_busy) {
        --reject_busy;
        return XIAOTAI_ERR_BUSY;
    }
    if (ref.opaque[1] == 71U) {
        xiaotai_signal_give(&view_entered);
        assert(xiaotai_signal_take(&view_resume, 2000));
    }
    if (ref.opaque[1] >= 71U && ref.opaque[1] <= 73U)
        atomic_fetch_or(&rejected_refs, 1U << (ref.opaque[1] - 71U));
    if (reason == XIAOTAI_CLOUD_SERVICE_VOIP_BUSY) pause_view(WX_REJECT);
    if (pause_at == WX_REJECT) assert(*(uint32_t *)cs == 0xC10D5E55U);
    if (valid_invite == ref.opaque[1]) valid_invite = 0;
    wx_reject_reason = reason;
    ++wx_reject_count;
    return XIAOTAI_OK;
}

static xiaotai_err_t video_sub(xiaotai_cloud_service_session *cs, uint64_t rtc, uint8_t stream, bool on)
{
    assert(cs && rtc == g_cloud.last_rtc_gen && on);
    sub_video = stream;
    return g_cloud.rtc_sub_video_err;
}

static xiaotai_err_t read_member(xiaotai_cloud_service_session *cs, uint64_t rtc, uint64_t revision,
                                  uint16_t index, xiaotai_cloud_service_room_member *out)
{
    assert(cs && rtc == g_cloud.last_rtc_gen && revision == (index ? 8 : 0));
    *out = (xiaotai_cloud_service_room_member){.revision = 8, .count = 2, .speaking = true};
    strcpy(out->name, index ? "B" : "A");
    return XIAOTAI_OK;
}

static xiaotai_err_t sync_room(xiaotai_cloud_service_session *cs, xiaotai_cloud_service_room *out)
{
    pause_view(ROOM_SYNC);
    if (pause_at == ROOM_SYNC) assert(*(uint32_t *)cs == 0xC10D5E55U);
    return fc_room_assignment(cs, out);
}

static xiaotai_cloud_service_peer_video matching_peer(void)
{
    uint8_t up, down;
    live_call_profile(test_caps, &up, &down);
    return (xiaotai_cloud_service_peer_video){live_profile_video(down), live_profile_video(up)};
}

static void install_extensions(void *ctx)
{
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.voip_call = wx_call;
    ops.voip_access = wx_access;
    ops.voip_cancel = wx_cancel;
    ops.voip_reject = xiaotai_live_cloud_ops_production().voip_reject;
    ops.rtc_subscribe_video = video_sub;
    ops.room_member_read = read_member;
    ops.room_assignment = sync_room;
    xiaotai_live_set_cloud(ctx, &ops);
    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.get_video_capabilities = query_caps;
    xiaotai_live_set_media(&media);
    g_media.preferred = XIAOTAI_VIDEO_OFF;
    occupied_attempt = valid_invite = cancel_busy = wx_calls = 0;
    wx_attempt = sub_video = wx_cancel_count = wx_reject_count = wx_reject_reason = 0;
    const xiaotai_cloud_service_contact_stats stats = {
        .has_first_wechat = true, .wechat = 1, .dropped = 1, .first_wechat.name = "First"};
    const xiaotai_cloud_service_contact rows[] = {
        {.id = "device", .peer_video = matching_peer()},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "first", .peer_video = matching_peer()},
    };
    assert(!xiaotai_live_set_book(rows, 2, &stats));
}

static void wx_job(void *ctx) { live_voip_signal(ctx); }
static void room_job(void *ctx) { live_room_signal(ctx); }

static void wx_reply(uint8_t kind, uint64_t attempt, uint64_t ref, bool video)
{
    xiaotai_cloud_service_voip_signal sig = {.online_gen = 1, .attempt = attempt, .kind = kind, .ref = {{1, ref}}};
    sig.video = video;
    sig.video_dir = video ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV : XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO;
    sig.peer_video = matching_peer();
    if ((kind == XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING && snap_now().call.state == XIAOTAI_UI_CALL_IDLE) ||
        (kind == XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED && attempt == occupied_attempt)) valid_invite = ref;
    if (attempt && attempt == occupied_attempt && kind == XIAOTAI_CLOUD_SERVICE_VOIP_REJECTED)
        occupied_attempt = 0;
    assert(!xiaotai_run(wx_job, &sig));
    settle();
}

static void wx_event(uint8_t kind, uint64_t attempt, uint64_t ref)
{
    wx_reply(kind, attempt, ref, false);
}

static void closed_event(uint64_t rtc)
{
    xiaotai_cloud_service_rtc_event ev = {.generation = rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED};
    assert(!xiaotai_live_feed_rtc_event(&ev));
    settle();
    assert(xiaotai_lease_idle());
}

static enum { MEMBERS_OLD, MEMBERS_OOM, MEMBERS_CHANGED, MEMBERS_NEW, MEMBERS_EMPTY } member_reply;

static xiaotai_err_t changing_member(xiaotai_cloud_service_session *cs, uint64_t rtc, uint64_t revision,
                                     uint16_t index, xiaotai_cloud_service_room_member *out)
{
    if (member_reply == MEMBERS_OLD) return read_member(cs, rtc, revision, index, out);
    assert(cs && rtc == g_cloud.last_rtc_gen && revision == (index ? 9U : 0U));
    if (member_reply == MEMBERS_EMPTY) return XIAOTAI_ERR_NOT_FOUND;
    if (member_reply == MEMBERS_OOM && !index) xiaotai_mem_host_fail_nth(1U);
    *out = (xiaotai_cloud_service_room_member){.revision = 9U, .count = 3U};
    if (member_reply == MEMBERS_CHANGED && index == 1U) ++out->revision;
    strcpy(out->name, "new");
    return XIAOTAI_OK;
}

static void check_member_storage(unsigned members)
{
    static xiaotai_mem_host_ledger_entry_t entries[XIAOTAI_MEM_HOST_LEDGER_CAPACITY];
    size_t count = 0U;
    assert(xiaotai_mem_host_ledger_snapshot(entries, XIAOTAI_MEM_HOST_LEDGER_CAPACITY, &count));
    unsigned tables = 0U;
    for (size_t i = 0; i < count; ++i) {
        if (entries[i].kind != XIAOTAI_MEM_BULK) continue;
        const size_t row = sizeof(xiaotai_ui_room_member_t);
        if (entries[i].bytes == 2U * row || entries[i].bytes == 3U * row) {
            assert(entries[i].bytes == members * row);
            ++tables;
        }
    }
    assert(tables == (members ? 1U : 0U));
}

static void test_room_member_storage(void)
{
    xiaotai_mem_host_ledger_start();
    for (unsigned end = 0; end < 3U; ++end) {
        boot_env(3000U, 3000U);
        xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
        ops.room_member_read = changing_member;
        xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)1, &ops);
        member_reply = MEMBERS_OLD;
        view_post(XIAOTAI_UI_ROOM_JOIN, 0);
        join_ack();
        const uint64_t rtc = g_cloud.last_rtc_gen;
        xiaotai_ui_room_member_t m;
        for (member_reply = MEMBERS_OOM; member_reply <= MEMBERS_CHANGED; ++member_reply) {
            feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED, 0, XIAOTAI_OK, NULL);
            assert(snap_now().room_members == 2U);
            assert(!xiaotai_ui_room_member(snap_now().revision, 0, &m) && !strcmp(m.name, "A") && m.speaking);
            assert(!xiaotai_mem_host_fail_pending());
            check_member_storage(2U);
        }
        if (!end) {
            member_reply = MEMBERS_EMPTY;
            feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED, 0, XIAOTAI_OK, NULL);
            assert(!snap_now().room_members);
            assert(xiaotai_ui_room_member(snap_now().revision, 0, &m) == XIAOTAI_ERR_NOT_FOUND);
            check_member_storage(0U);
        }
        member_reply = MEMBERS_NEW;
        feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED, 0, XIAOTAI_OK, NULL);
        assert(snap_now().room_members == 3U);
        assert(!xiaotai_ui_room_member(snap_now().revision, 2, &m) && !strcmp(m.name, "new"));
        check_member_storage(3U);
        if (!end) view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);
        else if (end == 1U) closed_event(rtc);
        else xiaotai_live_reset();
        check_member_storage(0U);
    }
    puts("  [pass] room_member_storage");
}

static void set_link(bool up)
{
    g_asm.net.online = up;
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    settle();
}

static void ring_device(uint64_t online_generation, const char *room)
{
    xiaotai_cloud_service_call_signal ring = {
        .online_generation = online_generation, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .caller_id = "peer"};
    snprintf(ring.room_id, sizeof ring.room_id, "%s", room);
    assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
}

static void pass_ms(uint32_t ms)
{
    xiaotai_os_host_advance_us((int64_t)ms * 1000);
    settle();
}

/* A device call that is ringing when Wi-Fi drops can still be answered once the
 * device is online again, and its page ends after eight seconds offline. */
static void test_ringing_across_link_drop(void)
{
    boot_env(30000U, 15000U);
    set_link(true);
    ring_device(1U, "link-1");
    set_link(false);
    pass_ms(5000U);
    set_link(true);
    assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
    pass_ms(5000U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    /* The next drop has its own eight seconds. */
    set_link(false);
    pass_ms(5000U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    set_link(true);
    assert(xiaotai_live_set_online(true, 3U) == XIAOTAI_OK);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    xiaotai_ui_snapshot_t s = wait_for_call_state(snap_now().call.generation, XIAOTAI_UI_CALL_TALKING, 1000U);
    assert(s.call.state == XIAOTAI_UI_CALL_TALKING);
    /* A connected call is left to its own transport event. */
    set_link(false);
    pass_ms(8100U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);

    if (g_cloud.call_hangup_calls != 1 || strcmp(g_cloud.last_hangup_room, "link-1")) abort();
    set_link(true);
    assert(xiaotai_live_set_online(true, 4U) == XIAOTAI_OK);
    ring_device(4U, "link-2");
    set_link(false);
    pass_ms(7000U);
    set_link(true); /* Wi-Fi alone is not enough, the cloud login is still missing */
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    pass_ms(1100U);
    s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && !s.call.ringing && s.call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
    puts("  [pass] ringing_across_link_drop");
}

/* A WeChat invitation dies with its online generation, so nothing is left to wait for. */
static void test_wechat_ringing_ends_with_link(void)
{
    boot_env(30000U, 15000U);
    install_extensions(&g_cloud);
    set_link(true);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 41);
    assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const unsigned rejected = (unsigned)wx_reject_count;
    set_link(true); /* a provisioning refresh with the link still up changes nothing */
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    set_link(false);
    assert(!tone);
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && !s.call.ringing && s.call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
    assert(wx_reject_count == rejected); /* nothing is sent without a link */
    puts("  [pass] wechat_ringing_ends_with_link");
}

/* A new drop cancels the old timer and gets eight seconds of its own. */
static void test_second_link_drop_has_own_limit(void)
{
    /* The login notice may overtake the Wi-Fi one, or follow it. */
    for (unsigned login_first = 0U; login_first < 2U; ++login_first) {
        boot_env(30000U, 15000U);
        set_link(true);
        ring_device(1U, "link-1");
        set_link(false);
        pass_ms(3000U);
        if (login_first) assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
        set_link(true);
        if (!login_first) assert(xiaotai_live_set_online(true, 2U) == XIAOTAI_OK);
        pass_ms(1000U);
        set_link(false);
        pass_ms(5000U); /* nine seconds after the first drop, five after the second */
        assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
        pass_ms(3100U);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    }
    puts("  [pass] second_link_drop_has_own_limit");
}

/* An online notice that was queued before the drop does not stop the eight seconds. */
static void test_late_online_notice_keeps_link_limit(void)
{
    boot_env(30000U, 15000U);
    set_link(true);
    ring_device(1U, "link-1");
    set_link(false);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    assert(xiaotai_live_set_online(false, 0U) == XIAOTAI_OK);
    pass_ms(8100U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    puts("  [pass] late_online_notice_keeps_link_limit");
}

/* A reset takes the running limit with it, also when the framework stays up. */
static void test_reset_drops_the_link_limit(void)
{
    static const xiaotai_live_config_t config = {.version = XIAOTAI_LIVE_CONFIG_VERSION,
        .size = sizeof config, .ring_timeout_ms = 30000U, .answer_timeout_ms = 15000U};
    boot_env(30000U, 15000U);
    set_link(true);
    ring_device(1U, "link-1");
    set_link(false);
    pass_ms(3000U);
    xiaotai_live_reset();
    assert(xiaotai_live_register(&config) == XIAOTAI_OK);
    const xiaotai_live_assembly_hooks_t hooks = {
        .net_snapshot = fa_net_snapshot, .pump_start = fa_pump_start, .pump_stop = fa_pump_stop};
    xiaotai_live_set_assembly(&hooks);
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)0x1, &k_fake_cloud_ops);
    set_link(true);
    assert(xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
    ring_device(1U, "link-2");
    set_link(false);
    pass_ms(5500U); /* eight and a half seconds after the drop before the reset */
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    pass_ms(2700U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    puts("  [pass] reset_drops_the_link_limit");
}

/* Only ringing ends here. A WeChat call that was answered is left to its transport. */
static void test_answered_wechat_survives_link_drop(void)
{
    boot_env(30000U, 15000U);
    install_extensions(&g_cloud);
    set_link(true);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 41);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    settle();
    const uint8_t before = snap_now().call.state;
    assert(before != XIAOTAI_UI_CALL_RINGING && before != XIAOTAI_UI_CALL_IDLE);
    set_link(false);
    assert(snap_now().call.state == before);
    puts("  [pass] answered_wechat_survives_link_drop");
}

/* The product installs its network hook through xiaotai_live_business_install. */
static void test_ringing_link_drop_installed(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    for (unsigned wechat = 0U; wechat < 2U; ++wechat) {
        memset(&g_live_asm, 0, sizeof g_live_asm);
        g_live_asm.net = (xiaotai_live_network_t){.generation = 1U, .up = true, .ipv4 = true};
        boot_with_pump(30000U, 15000U, &pump);
        if (wechat) install_extensions(&g_cloud);
        assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
        if (wechat) wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 41);
        else ring_device(1U, "link-1");
        assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
        g_live_asm.net.up = g_live_asm.net.ipv4 = false;
        assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
        settle();
        assert(snap_now().call.state == (wechat ? XIAOTAI_UI_CALL_IDLE : XIAOTAI_UI_CALL_RINGING));
        pass_ms(8100U);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    }
    puts("  [pass] ringing_link_drop_installed");
}

static void quiesce_call(void *ctx)
{
    (void)ctx;
    uint32_t ticket;
    assert(!xiaotai_quiesce_begin("test", &ticket));
    xiaotai_quiesce_end(ticket);
}

static void test_revoked_confirmation(void)
{
    boot_env(500, 500);
    test_caps = (xiaotai_media_video_capabilities_t){.up_mask = 2};
    install_extensions(&g_cloud);
    deny_call = true;
    const uint8_t actions[] = {XIAOTAI_UI_WECHAT_VIDEO_DIAL, XIAOTAI_UI_WECHAT_AUDIO_DIAL, XIAOTAI_UI_DIAL};
    for (unsigned i = 0; i < sizeof actions; ++i) {
        const xiaotai_ui_snapshot_t before = snap_now();
        view_post(actions[i], before.contacts_generation);
        const xiaotai_ui_snapshot_t after = snap_now();
        assert(after.call.generation > before.call.generation && after.revision > before.revision);
        assert(after.call.state == XIAOTAI_UI_CALL_IDLE && after.call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
        assert(!wx_attempt && xiaotai_lease_idle());
    }
    deny_call = false;
    view_post(20, snap_now().contacts_generation);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    assert(!xiaotai_run(quiesce_call, NULL));
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && g_asm.pump_stops == 1);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 18);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(g_asm.pump_starts == 1 && snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    assert(g_media.prepare_calls == 1 && g_media.start_calls == 1);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(g_asm.pump_starts == 2);
    closed_event(g_cloud.last_rtc_gen);
}

static void test_incoming_duplex(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    boot_with_pump(500, 500, &pump);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 4, .down_mask = 2, .duplex_mask = 4, .screen_width = 320, .screen_height = 240};
    install_extensions(&g_cloud);
    const xiaotai_cloud_service_call_signal sig = {.online_generation = 1,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "video", .caller_id = "peer", .video = true,
        .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV, .peer_video = matching_peer()};
    assert(!xiaotai_live_feed_call_signal(&sig));
    settle();
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && snap_now().call.video);
    assert(g_media.down == XIAOTAI_VIDEO_H264 && g_media.prepared == XIAOTAI_VIDEO_MJPEG &&
           sub_video == 11 && g_live_asm.last_video_stream == 11);
    closed_event(g_cloud.last_rtc_gen);
}

/* The key poll still sees idle, but the incoming signal is already ahead
 * of the UI queue drain on the owner. Keep both jobs behind this turn. */
static void queue_idle_start(void *ctx)
{
    xiaotai_cloud_service_voip_signal *events = ctx;
    assert(!xiaotai_run(wx_job, &events[0]));
    if (events[1].kind) assert(!xiaotai_run(wx_job, &events[1]));
    const xiaotai_ui_request_t start = make_req(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_ui_post(&start) == XIAOTAI_OK);
}

static void test_idle_start_crosses_invitation(bool cancelled)
{
    boot_env(30000, 15000);
    install_extensions(&g_cloud);
    g_cloud.defer_rtc_connect = true;
    valid_invite = 33;
    xiaotai_cloud_service_voip_signal events[2] = {
        {.online_gen = 1, .kind = XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, .ref = {{1, 33}}},
    };
    if (cancelled) {
        events[1] = events[0];
        events[1].kind = XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED;
    }
    assert(!xiaotai_run(queue_idle_start, events));
    settle();
    const xiaotai_ui_snapshot_t after = snap_now();
    assert(after.ai.state == XIAOTAI_UI_SESSION_IDLE && !g_cloud.rtc_start_calls);
    if (cancelled) {
        assert(after.call.state == XIAOTAI_UI_CALL_IDLE);
        view_post(XIAOTAI_UI_AI_START, 0);
        assert(snap_now().ai.state == XIAOTAI_UI_SESSION_CONNECTING);
    } else {
        assert(after.call.state == XIAOTAI_UI_CALL_RINGING && after.call.ringing);
        view_post(XIAOTAI_UI_ANSWER, after.call.generation);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    }
}

static void test_reset_ringing_with_ai_before_ready(void)
{
    boot_env(5000, 500);
    install_extensions(&g_cloud);
    g_cloud.simulate_business_slot = true;
    g_cloud.defer_rtc_connect = true;
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 33);
    view_post(XIAOTAI_UI_AI_START, 0);
    assert(xiaotai_live_wait_workers_idle(0) == XIAOTAI_OK);
    const xiaotai_ui_snapshot_t snap = snap_now();
    assert(snap.call.state == XIAOTAI_UI_CALL_RINGING && snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING);
    assert(g_cloud.rtc_start_calls == 1 && atomic_load(&g_cloud.slot_occupied));
    const uint64_t rtc = g_cloud.last_rtc_gen;

    atomic_store(&g_p0_3_reset_done, false);
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "ai_wx_reset", .entry = p0_3_reset_thread, .stack_bytes = 8192U,
        .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
    };
    assert(!xiaotai_task_create(&cfg, &task));
    const int64_t deadline = xiaotai_time_us() + 2000000;
    while (!atomic_load(&g_p0_3_reset_done) && xiaotai_time_us() < deadline) xiaotai_delay_ms(1);
    assert(atomic_load(&g_p0_3_reset_done));
    assert(!tone);
    assert(g_cloud.rtc_idle_calls == 1 && g_cloud.last_rtc_gen == rtc && !atomic_load(&g_cloud.slot_occupied));
    assert(wx_reject_count == 1 && !valid_invite && xiaotai_lease_idle());
}

static void require_invitation(bool ok, const char *condition, int line)
{
    if (ok) return;
    fprintf(stderr, "invitation check failed at %d: %s\n", line, condition);
    abort();
}
#define ASSERT_INVITE(expr) require_invitation((expr), #expr, __LINE__)

static void test_answer_after_decline(void)
{
    for (unsigned missed = 0; missed < 2; ++missed) {
        boot_env(150, 15000);
        if (missed) {
            const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 1U};
            g_cloud.auto_rtc_connect = false;
            ASSERT_INVITE(!xiaotai_live_set_binding(&bound));
            settle();
            ASSERT_INVITE(g_cloud.rtc_start_calls == 1);
        }
        install_extensions(&g_cloud);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 31);
        const uint64_t first = snap_now().call.generation;
        if (!missed) view_post(XIAOTAI_UI_REJECT, first);
        ASSERT_INVITE(wait_for_call_state(first, XIAOTAI_UI_CALL_IDLE, 1000).call.state == XIAOTAI_UI_CALL_IDLE);
        ASSERT_INVITE(wx_reject_count == 1 && !valid_invite);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 32);
        const uint64_t second = snap_now().call.generation;
        ASSERT_INVITE(second != first && snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
        /* Redelivery of A after B has replaced the last ringing ticket. */
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 31);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED, 0, 31);
        ASSERT_INVITE(wx_reject_count == 1 && valid_invite == 32);
        const unsigned before = wx_accesses;
        const unsigned starts = g_cloud.rtc_start_calls;
        ASSERT_INVITE(!missed || (starts == 1 && !g_cloud.rtc_idle_calls));
        g_cloud.auto_rtc_connect = true;
        const int64_t start = xiaotai_time_us();
        view_post(XIAOTAI_UI_ANSWER, second);
        ASSERT_INVITE(wx_accesses == before + 1 && g_cloud.rtc_start_calls == starts + 1);
        ASSERT_INVITE(!missed || g_cloud.rtc_idle_calls == 1);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        ASSERT_INVITE(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && xiaotai_time_us() - start < 1000000);
        xiaotai_live_reset();
        ASSERT_INVITE(wx_reject_count == 1);
    }
}

static void test_offline_reject(void)
{
    test_answer_after_decline();
    for (unsigned timeout = 0; timeout < 2; ++timeout) {
        boot_env(150, 500);
        install_extensions(&g_cloud);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 21);
        const uint64_t gen = snap_now().call.generation;
        assert(!xiaotai_live_set_online(false, 0));
        reject_busy = 1;
        if (timeout) (void)wait_for_call_state(gen, XIAOTAI_UI_CALL_IDLE, 1000);
        else view_post(XIAOTAI_UI_REJECT, gen);
        const int64_t until = xiaotai_time_us() + 1000000;
        while (!wx_reject_count && xiaotai_time_us() < until) xiaotai_delay_ms(5);
        assert(wx_reject_count == 1 && !valid_invite);
        assert(!xiaotai_live_set_online(true, 1));
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 22);
        view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 23);
        assert(wx_reject_count == 2);
        xiaotai_live_reset();
        assert(wx_reject_count == 2); /* RTC already owns B. */
    }
    boot_env(500, 500);
    install_extensions(&g_cloud);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 24);
    g_cloud.rtc_start_err = XIAOTAI_FAIL;
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(wx_reject_count == 1 && !valid_invite);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 25);
    assert(!xiaotai_live_set_online(false, 0));
    xiaotai_live_set_cloud(NULL, NULL);
    reject_busy = 2;
    const unsigned before = notice_creates;
    const int64_t start = xiaotai_time_us();
    xiaotai_live_reset();
    ASSERT_INVITE(notice_creates == before + 1U && xiaotai_time_us() - start >= 100000);
    live_lock_acquire();
    assert(!g_live.call.notice_running[LIVE_NOTICE_REJECT]);
    live_lock_release();
    assert(wx_reject_count == 2 && !valid_invite);
}

static void post_while_subscribing(uint8_t action, uint64_t gen)
{
    const xiaotai_ui_request_t req = make_req(action, gen);
    assert(!xiaotai_ui_post(&req));
    assert(!xiaotai_run(on_settled, NULL));
    assert(xiaotai_signal_take(&s_settled, 500));
    assert(atomic_load(&g_cloud.business_held));
}

static void test_wechat_redial_during_cancel(void)
{
    boot_env(1000, 1000);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 4, .down_mask = 2, .duplex_mask = 4, .screen_width = 320, .screen_height = 240};
    install_extensions(&g_cloud);
    assert(!xiaotai_signal_init(&g_cloud.sub_audio_entered));
    assert(!xiaotai_signal_init(&g_cloud.sub_audio_release));
    g_cloud.sub_audio_sigs_ready = g_cloud.block_sub_audio = g_cloud.simulate_business_slot = true;
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    const uint64_t first = wx_attempt;
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, first, 17, true);
    assert(snap_now().call.video);
    const xiaotai_cloud_service_rtc_signal signal = {
        .generation = g_cloud.last_rtc_gen, .kind = XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED};
    assert(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL, NULL, &signal, sizeof signal));
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 1500));
    post_while_subscribing(XIAOTAI_UI_HANGUP, first);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && occupied_attempt == first);

    assert(!xiaotai_live_set_contacts(NULL, 0));
    post_while_subscribing(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    xiaotai_ui_wechat_view_t guide;
    assert(!xiaotai_ui_wechat_view(snap_now().revision, &guide) && guide.guide);
    assert(snap_now().call.end_reason != XIAOTAI_UI_CLOUD_FAILED && wx_calls == 1);

    const xiaotai_cloud_service_contact_stats stats = {
        .has_first_wechat = true, .wechat = 1, .first_wechat.name = "First"};
    const xiaotai_cloud_service_contact row = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "first", .peer_video = matching_peer()};
    assert(!xiaotai_live_set_book(&row, 1, &stats));
    post_while_subscribing(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    const xiaotai_ui_call_t failed = snap_now().call;
    assert(failed.state == XIAOTAI_UI_CALL_IDLE && failed.generation > first);
    assert(failed.end_reason == XIAOTAI_UI_CLOUD_FAILED && wx_calls == 1 && !wx_cancel_count);
    assert(!strcmp(failed.peer, "First") && failed.video && !snap_now().call_is_wechat);

    xiaotai_signal_give(&g_cloud.sub_audio_release);
    settle();
    const int64_t deadline = xiaotai_time_us() + 1000000;
    while (!wx_cancel_count && xiaotai_time_us() < deadline) xiaotai_delay_ms(10);
    assert(wx_cancel_count == 1 && !occupied_attempt && wx_calls == 1);
    xiaotai_signal_deinit(&g_cloud.sub_audio_entered);
    xiaotai_signal_deinit(&g_cloud.sub_audio_release);
    g_cloud.sub_audio_sigs_ready = false;
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && wx_attempt > failed.generation && wx_calls == 2);
    view_post(XIAOTAI_UI_HANGUP, wx_attempt);
}

static void test_offline_cancel(void)
{
    for (unsigned timeout = 0; timeout < 2; ++timeout) {
        boot_env(120, 500);
        install_extensions(&g_cloud);
        view_post(20, snap_now().contacts_generation);
        assert(occupied_attempt && !g_cloud.rtc_start_calls);
        assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGBACK);
        assert(!xiaotai_live_set_online(false, 0));
        cancel_busy = 1;
        if (timeout) (void)wait_for_call_state(wx_attempt, XIAOTAI_UI_CALL_IDLE, 1000);
        else view_post(XIAOTAI_UI_HANGUP, wx_attempt);
        const int64_t deadline = xiaotai_time_us() + 1000000;
        do {
            xiaotai_delay_ms(10);
            settle();
        } while (!wx_cancel_count && xiaotai_time_us() < deadline);
        assert(wx_cancel_count == 1 && !occupied_attempt);
        assert(!tone);
        assert(!xiaotai_live_set_online(true, 2));
        const xiaotai_cloud_service_contact_stats stats = {.has_first_wechat = true, .first_wechat.name = "First"};
        assert(!xiaotai_live_set_book(NULL, 0, &stats));
        view_post(20, snap_now().contacts_generation);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING && occupied_attempt);
        /* Reset has to drain an offline cancellation even with its retry
         * timer disabled and the live binding already detached. */
        assert(!xiaotai_live_set_online(false, 0));
        xiaotai_live_set_cloud(NULL, NULL);
        cancel_busy = 2;
        xiaotai_live_reset();
        assert(!tone);
        assert(wx_cancel_count == 2 && !occupied_attempt);
    }
}

static void test_answering_revision(void)
{
    boot_env(30000, 30000);
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap_now().contacts_generation);
    const xiaotai_ui_snapshot_t dialing = snap_now();
    assert(dialing.call.state == XIAOTAI_UI_CALL_DIALING);
    /* Keep the old link draining so CONNECTING cannot mask a missing publication. */
    live_lock_acquire();
    g_live.draining_rtc_gen = 17U;
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    live_lock_release();
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17);
    const xiaotai_ui_snapshot_t answering = snap_now();
    assert(answering.call.state == XIAOTAI_UI_CALL_ANSWERING);
    assert(answering.revision > dialing.revision);
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    view_post(XIAOTAI_UI_HANGUP, wx_attempt);
}

static void test_extensions(void)
{
    const xiaotai_live_pump_t pump = {.start = asm_pump_start_cb, .stop = asm_pump_stop_cb};
    for (unsigned phase = 0; phase < 2; ++phase) {
        boot_with_pump(30000, 30000, &pump);
        install_extensions(&g_cloud);
        g_cloud.defer_rtc_connect = true;
        view_post(20, snap_now().contacts_generation);
        xiaotai_os_host_advance_us(25000000);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17);
        xiaotai_cloud_service_rtc_event ev = {.generation = g_cloud.last_rtc_gen,
                                              .state = XIAOTAI_CLOUD_SERVICE_RTC_READY};
        assert(!xiaotai_live_feed_rtc_event(&ev));
        settle();
        xiaotai_os_host_advance_us(30000000);
        settle();
        assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
        if (phase) {
            ev.state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED;
            assert(!xiaotai_live_feed_rtc_event(&ev));
            settle();
            xiaotai_os_host_advance_us(30000000);
            assert(!xiaotai_live_feed_rtc_event(&ev)); /* duplicate must not extend confirmation */
            settle();
            assert(snap_now().call.cloud_connected);
        }
        xiaotai_os_host_advance_us(6000000);
        settle();
        assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    }
    for (unsigned i = 0; i < 6; ++i) {
        memset(&g_live_asm, 0, sizeof g_live_asm);
        boot_with_pump(600, 600, &pump);
        bool wx = i < 3, duplex = i == 2 || i == 4;
        test_caps = (xiaotai_media_video_capabilities_t){.up_mask = i == 5 ? 0 : 4, .down_mask = 2,
                                                         .duplex_mask = duplex || i == 3 ? 4 : 0,
                                                         .screen_width = 320, .screen_height = 240};
        install_extensions(&g_cloud);
        const uint8_t actions[] = {20, 21, 21, 23, 24, 24};
        view_post(actions[i], snap_now().contacts_generation);
        xiaotai_ui_snapshot_t snap = snap_now();
        assert(snap.call.state == XIAOTAI_UI_CALL_DIALING);
        xiaotai_ui_video_view_t v;
        assert(!xiaotai_ui_video_view(snap.revision, &v));
        assert(v.up_mask == test_caps.up_mask && v.down_video == (duplex || i == 5) && v.up_video == (i && i != 5 ? 2 : 0));
        if (wx) {
            assert(wx_dir == i && !g_cloud.rtc_start_calls);
            wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt + 1, 17);
            assert(!g_cloud.rtc_start_calls);
            wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17, i != 0);
            wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17, i != 0);
            wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ENDED, wx_attempt, 18);
            assert(g_cloud.rtc_connect_calls == 1 && !g_live_asm.pump_starts);
            assert(!g_media.prepare_calls && !g_media.start_calls && !g_cloud.rtc_sub_audio_calls);
            feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
        } else {
            xiaotai_cloud_service_call_signal answer = {.online_generation = 1,
                .video = true, .peer_video = matching_peer(), .video_dir = XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV,
                .kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED, .room_id = "out-room-1"};
            assert(!xiaotai_live_feed_call_signal(&answer));
            feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
        }
        assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING && g_live_asm.pump_starts == 1);
        if (wx) {
            assert(g_cloud.rtc_sub_audio_calls == 1 && !g_cloud.last_sub_audio_stream);
            assert(g_media.prepare_calls == 1 && g_media.start_calls == 1 && g_media.prepared == v.up_video);
        }
        assert(g_live_asm.last_audio_stream == (wx ? 0 : 10));
        assert(g_live_asm.last_video_stream == (wx ? (i ? 1 : 0) : 11));
        assert(sub_video == (v.down_video ? (wx ? 1 : 11) : 0) && g_media.down == v.down_video);
        closed_event(g_cloud.last_rtc_gen);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && g_live_asm.pump_stops == 1);
        assert(xiaotai_ui_video_view(snap.revision, &v) == XIAOTAI_ERR_INVALID_STATE);
    }
    boot_env(500, 500);
    test_caps = (xiaotai_media_video_capabilities_t){
        .up_mask = 4, .down_mask = 2, .duplex_mask = 4, .screen_width = 320, .screen_height = 240};
    install_extensions(&g_cloud);
    view_post(XIAOTAI_UI_WECHAT_VIDEO_DIAL, snap_now().contacts_generation);
    assert(snap_now().call.video);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && !g_media.prepare_calls);
    assert(snap_now().call.end_reason == XIAOTAI_UI_MEDIA_FAILED && !sub_video);
    /* A failed stream-0 subscription must never reach camera preparation. */
    boot_env(500, 500);
    install_extensions(&g_cloud);
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 19, true);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(snap_now().call.video && !g_media.prepare_calls && !g_media.start_calls);
    g_cloud.rtc_sub_audio_err = XIAOTAI_FAIL;
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(g_cloud.rtc_sub_audio_calls == 1 && !g_cloud.last_sub_audio_stream);
    assert(!g_media.prepare_calls && !g_media.start_calls && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    boot_env(120, 600);
    install_extensions(&g_cloud);
    view_post(20, snap_now().contacts_generation);
    view_post(XIAOTAI_UI_HANGUP, wx_attempt);
    assert(wx_cancel_count == 1);
    view_post(20, snap_now().contacts_generation);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_REJECTED, wx_attempt, 17);
    assert(snap_now().call.end_reason == XIAOTAI_UI_PEER_REJECT);
    view_post(20, snap_now().contacts_generation);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED, wx_attempt, 17);
    closed_event(g_cloud.last_rtc_gen);
    assert(!g_asm.pump_starts && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 16);
    assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
    view_post(XIAOTAI_UI_REJECT, snap_now().call.generation);
    assert(!tone);
    assert(wx_reject_count == 1 && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 17);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 17);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 18);
    assert(wx_reject_count == 2);
    assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(!tone);
    assert(!g_asm.pump_starts);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_ENDED, 0, 17);
    assert(xiaotai_lease_idle());
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 19);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED, 0, 19);
    assert(!tone);
    assert(snap_now().call.end_reason == XIAOTAI_UI_PEER_CANCEL);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 20);
    assert(wait_for_call_state(snap_now().call.generation, XIAOTAI_UI_CALL_IDLE, 1000).call.end_reason ==
           XIAOTAI_UI_RING_TIMEOUT);
    assert(!tone);
    const xiaotai_cloud_service_contact device = {.id = "device"};
    assert(!xiaotai_live_set_contacts(&device, 1));
    view_post(21, snap_now().contacts_generation);
    xiaotai_ui_wechat_view_t guide;
    assert(!xiaotai_ui_wechat_view(snap_now().revision, &guide) && guide.guide);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && !g_cloud.last_dial_peer[0]);

    view_post(22, 0);
    assert(!g_cloud.room_create_calls);
    g_cloud.assigned_room = (xiaotai_cloud_service_room){.id = "room", .code = "111111", .assigned = true, .version = 2};
    xiaotai_cloud_service_room_signal sig = {.online_generation = 2, .assignment_version = 2,
        .kind = XIAOTAI_CLOUD_SERVICE_ROOM_ASSIGNMENT_CHANGED, .room_id = "room"};
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(!snap_now().room_code[0]);
    sig.online_generation = 1;
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(!strcmp(snap_now().room_code, "111111"));
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    xiaotai_ui_room_member_t m;
    assert(snap_now().room_members == 2 && !xiaotai_ui_room_member(snap_now().revision, 1, &m));
    assert(m.speaking && !strcmp(m.name, "B"));
    sig.kind = XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED;
    strcpy(sig.room_id, "wrong");
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    strcpy(sig.room_id, "room");
    sig.assignment_version = 1;
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    sig.assignment_version = 2;
    assert(!xiaotai_run(room_job, &sig));
    settle();
    assert(xiaotai_lease_idle() && !snap_now().room_members);
    for (unsigned active = 0; active < 2; ++active) {
        boot_env(500, 500);
        view_post(XIAOTAI_UI_ROOM_JOIN, 0);
        if (active) join_ack();
        closed_event(g_cloud.last_rtc_gen);
        assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    }
}

static uint64_t ring_from(const char *room)
{
    xiaotai_cloud_service_call_signal sig = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .caller_id = "peer"};
    live_copy_utf8(sig.room_id, sizeof sig.room_id, room);
    assert(xiaotai_live_feed_call_signal(&sig) == XIAOTAI_OK);
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_settled, 1000U));
    return snap_now().call.generation;
}

static uint64_t talk_with(const char *room)
{
    const uint64_t gen = ring_from(room);
    view_post(XIAOTAI_UI_ANSWER, gen);
    assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);
    return gen;
}

/* Post without waiting for the workers: the platform is still holding its answer. */
static void post_owner(uint8_t action, uint64_t gen)
{
    const xiaotai_ui_request_t req = make_req(action, gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_settled, 1000U));
}

static bool wait_until(bool (*done)(void), uint32_t ms)
{
    const int64_t until = xiaotai_time_us() + (int64_t)ms * 1000;
    while (!done()) {
        if (xiaotai_time_us() >= until) return false;
        xiaotai_delay_ms(2U);
    }
    return true;
}

static bool live_flag(const bool *flag)
{
    live_lock_acquire();
    const bool set = *flag;
    live_lock_release();
    return set;
}

static bool call_idle(void) { return snap_now().call.state == XIAOTAI_UI_CALL_IDLE; }
static bool call_talking(void) { return snap_now().call.state == XIAOTAI_UI_CALL_TALKING; }
static bool call_dialing(void) { return snap_now().call.state == XIAOTAI_UI_CALL_DIALING; }
static bool dial_failed(void) { return snap_now().call.end_reason == XIAOTAI_UI_CLOUD_FAILED; }
static bool call_timed_out(void) { return snap_now().call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT; }
static bool ai_active(void) { return snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE; }
static bool view_active(void) { return snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE; }
static bool view_open(void) { return snap_now().view.state != XIAOTAI_UI_SESSION_IDLE; }
static bool room_open(void) { return snap_now().room.state != XIAOTAI_UI_SESSION_IDLE; }
static bool answer_waits(void)
{
    live_lock_acquire();
    const bool waiting = g_live.call.access_retry_gen != 0U;
    live_lock_release();
    return waiting;
}
static bool start_held(void) { return live_flag(&g_live.held_start.active); }
static bool nothing_held(void) { return !start_held(); }
static bool held_invite(void)
{
    live_lock_acquire();
    const bool there = g_live.held_start.item.req.invite.code[0] != '\0';
    live_lock_release();
    return there;
}
static bool listening(void)
{
    live_lock_acquire();
    const bool standby = g_live.view.role == VIEW_STANDBY;
    live_lock_release();
    return standby;
}
static bool guide_shown(void)
{
    live_lock_acquire();
    const bool shown = g_live.guide != 0U;
    live_lock_release();
    return shown;
}
static bool hung_up(void) { return g_cloud.call_hangup_calls != 0U; }
static bool command_sent(void) { return g_cloud.rtc_cmd_calls != 0U; }

static void end_while_platform_waits(enum view_pause point, uint8_t action, uint64_t gen, uint8_t reason)
{
    pause_at = point;
    const int64_t posted = xiaotai_time_us();
    post_owner(action, gen);
    assert(xiaotai_time_us() - posted <= 100000);
    assert(xiaotai_signal_take(&view_entered, 1000U));
    const xiaotai_ui_snapshot_t s = snap_now();
    assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == reason);
}

static void platform_answers(void)
{
    pause_at = VIEW_NONE;
    xiaotai_signal_give(&view_resume);
}

static void boot_call_end(uint32_t answer_ms)
{
    static uint32_t cloud_ctx = 0xC10D5E55U;
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer",
        .peer_video.down_video = XIAOTAI_CLOUD_SERVICE_CODEC_H264};
    boot_env(5000U, answer_ms);
    live_set_video_caps((xiaotai_media_video_capabilities_t){.up_mask = 2});
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)&cloud_ctx, &k_fake_cloud_ops);
    assert(!xiaotai_live_set_contacts(&peer, 1U));
    settle();
    assert(xiaotai_signal_init(&view_entered) == XIAOTAI_OK && xiaotai_signal_init(&view_resume) == XIAOTAI_OK);
}

static void finish_call_end(void)
{
    assert(!g_cloud.end_clashes); /* nothing met the slot the notice was in */
    xiaotai_live_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&view_entered);
    xiaotai_signal_deinit(&view_resume);
}

static void test_media_ringtone(void)
{
    /* A failed start owns no generation. Both cancel doubles reject an unowned ID. */
    for (unsigned mix = 0; mix < 2; ++mix) {
        boot_env(5000, 5000);
        xiaotai_live_media_ops_t media = k_fake_media_ops;
        media.prompt_start = unsupported_prompt;
        media.mix_start = unsupported_mix;
        xiaotai_live_set_media(&media);
        if (mix) view_post(XIAOTAI_UI_AI_START, 0);
        const uint64_t gen = talk_with("silent-ring");
        assert(!tone && unsupported_prompts == 1 && unsupported_mixes == mix);
        view_post(XIAOTAI_UI_HANGUP, gen);
        assert(call_idle());
    }

    boot_env(5000, 5000);
    const uint64_t pending = ring_from("failed-start");
    g_media.start_status = XIAOTAI_MEDIA_IO;
    view_post(XIAOTAI_UI_AI_START, 0);
    assert(tone && !mixed_into && g_media.stop_calls == 1);
    view_post(XIAOTAI_UI_REJECT, pending);
    assert(!tone);

    boot_env(150, 500);
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    assert(!xiaotai_live_set_contacts(&peer, 1));
    const uint64_t before = last_tone;
    atomic_store(&s_fail_worker_create, true);
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    atomic_store(&s_fail_worker_create, false);
    assert(call_idle() && dial_failed() && last_tone == before);

    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGBACK);
    const uint64_t dial = snap_now().call.generation;
    assert(wait_for_call_state(dial, XIAOTAI_UI_CALL_IDLE, 2000).call.end_reason == XIAOTAI_UI_ANSWER_TIMEOUT);
    settle();
    assert(!tone);

    boot_env(5000, 5000);
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    settle();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t room = g_cloud.last_rtc_gen;
    const uint64_t call = ring_from("room-ring");
    assert(tone && mixed_into == room);
    view_post(XIAOTAI_UI_REJECT, call);
    assert(!tone && !g_media.stop_calls && snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    xiaotai_live_reset();

    boot_env(5000, 5000);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t view = g_cloud.last_rtc_gen;
    (void)ring_from("view-ring");
    assert(tone && mixed_into == view);
    const xiaotai_cloud_service_call_signal cancel = {
        .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, .room_id = "view-ring"};
    assert(!xiaotai_live_feed_call_signal(&cancel));
    settle();
    assert(!tone && !g_media.stop_calls && snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t next = ring_from("next-ring");
    assert(tone && mixed_into == view);
    closed_event(view);
    settle();
    assert(!mixed_into && tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
    assert(snap_now().call.generation == next && snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    xiaotai_live_set_media(NULL); /* Cleanup can detach the assembly before reset. */
    xiaotai_live_reset();
    assert(!tone);
}

static void test_answer_first_stop(void)
{
    static const char *const sources[] = {
        "answer_budget", "dial_timeout", "backend_error", "peer_cancel", "peer_hangup", "local_hangup"
    };
    for (unsigned i = 0; i < sizeof sources / sizeof *sources; ++i) {
        boot_call_end(15000);
        g_cloud.auto_rtc_connect = false;
        const uint64_t gen = ring_from("private-room");
        FILE *log = tmpfile();
        int saved = dup(STDERR_FILENO);
        assert(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
        view_post(XIAOTAI_UI_ANSWER, gen);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
        const unsigned elapsed = i ? 14831 : 15000;
        xiaotai_os_host_advance_us(elapsed * 1000LL);
        xiaotai_cloud_service_rtc_event ev = {.generation = g_cloud.last_rtc_gen,
            .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = i == 1 ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL};
        if (i == 1 || i == 2) assert(!xiaotai_live_feed_rtc_event(&ev));
        if (i == 3 || i == 4) {
            xiaotai_cloud_service_call_signal sig = {.online_generation = 1, .room_id = "private-room",
                .kind = i == 3 ? XIAOTAI_CLOUD_SERVICE_CALL_CANCEL : XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL};
            assert(!xiaotai_live_feed_call_signal(&sig));
        }
        if (i == 5) view_post(XIAOTAI_UI_HANGUP, gen);
        assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_IDLE, 1000).call.state == XIAOTAI_UI_CALL_IDLE);
        ev.state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED;
        assert(!xiaotai_live_feed_rtc_event(&ev));
        xiaotai_os_host_advance_us(2000000);
        settle();
        fflush(stderr);
        assert(dup2(saved, STDERR_FILENO) >= 0);
        close(saved);
        rewind(log);
        char line[512];
        unsigned stops = 0;
        while (fgets(line, sizeof line, log)) {
            if (!strstr(line, "first_stop=")) continue;
            unsigned long long ms;
            const char *field = strstr(line, "elapsed_ms=");
            assert(!strstr(line, "private-room") && strstr(line, sources[i]));
            assert(field && sscanf(field, "elapsed_ms=%llu", &ms) == 1 && ms >= elapsed && ms < elapsed + 150);
            ++stops;
        }
        fclose(log);
        assert(stops == 1);
        finish_call_end();
    }
}

static void test_device_terminals(void)
{
    static const struct {
        uint8_t state;
        xiaotai_cloud_service_signal_kind kind;
        uint8_t reason;
    } cases[] = {
        {XIAOTAI_UI_CALL_DIALING, XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_PEER_CANCEL},
        {XIAOTAI_UI_CALL_DIALING, XIAOTAI_CLOUD_SERVICE_CALL_REJECT, XIAOTAI_UI_PEER_REJECT},
        {XIAOTAI_UI_CALL_DIALING, XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, XIAOTAI_UI_PEER_HANGUP},
        {XIAOTAI_UI_CALL_RINGING, XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_PEER_CANCEL},
        {XIAOTAI_UI_CALL_RINGING, XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, XIAOTAI_UI_PEER_HANGUP},
        {XIAOTAI_UI_CALL_CONNECTING, XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_PEER_CANCEL},
        {XIAOTAI_UI_CALL_CONNECTING, XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, XIAOTAI_UI_PEER_HANGUP},
        {XIAOTAI_UI_CALL_TALKING, XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_PEER_CANCEL},
        {XIAOTAI_UI_CALL_TALKING, XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, XIAOTAI_UI_PEER_HANGUP},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        boot_call_end(5000U);
        const uint8_t state = cases[i].state;
        g_cloud.auto_rtc_connect = state != XIAOTAI_UI_CALL_CONNECTING;
        xiaotai_cloud_service_call_signal sig = {.online_generation = 1U, .kind = cases[i].kind,
                                                .room_id = "out-room-1"};
        if (state == XIAOTAI_UI_CALL_DIALING || state == XIAOTAI_UI_CALL_TALKING) {
            const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
            assert(!xiaotai_live_set_online(true, 2U));
            assert(!xiaotai_live_set_contacts(&peer, 1U));
            settle();
            view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
            assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGBACK);
            assert(!xiaotai_live_feed_call_signal(&sig)); /* previous online generation */
            sig.online_generation = 2U;
            if (state == XIAOTAI_UI_CALL_TALKING || sig.kind == XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL) {
                xiaotai_cloud_service_call_signal answer = sig;
                answer.kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED;
                assert(!xiaotai_live_feed_call_signal(&answer));
                if (state == XIAOTAI_UI_CALL_TALKING)
                    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
            }
        } else {
            const uint64_t gen = ring_from(sig.room_id);
            assert(tone_asset == XIAOTAI_MEDIA_PROMPT_RINGTONE);
            if (state != XIAOTAI_UI_CALL_RINGING) view_post(XIAOTAI_UI_ANSWER, gen);
        }
        if (state != XIAOTAI_UI_CALL_DIALING) {
            xiaotai_cloud_service_call_signal reject = sig;
            reject.kind = XIAOTAI_CLOUD_SERVICE_CALL_REJECT;
            assert(!xiaotai_live_feed_call_signal(&reject));
        }
        xiaotai_cloud_service_call_signal wrong = sig;
        live_copy_utf8(wrong.room_id, sizeof wrong.room_id, "out-room-");
        assert(!xiaotai_live_feed_call_signal(&wrong));
        wrong.room_id[0] = '\0';
        assert(!xiaotai_live_feed_call_signal(&wrong));
        settle();
        assert(snap_now().call.state == state && !snap_now().recent_calls_count);

        assert(!xiaotai_live_feed_call_signal(&sig));
        assert(!xiaotai_live_feed_call_signal(&sig));
        sig.kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED;
        assert(!xiaotai_live_feed_call_signal(&sig));
        settle();
        const xiaotai_ui_snapshot_t end = snap_now();
        assert(!tone);
        assert(end.call.state == XIAOTAI_UI_CALL_IDLE && end.call.end_reason == cases[i].reason);
        assert(end.recent_calls_count == 1U && xiaotai_lease_idle());
        assert(g_cloud.rtc_idle_calls == (state == XIAOTAI_UI_CALL_RINGING ? 0U : 1U));
        assert(g_media.stop_calls == g_media.start_calls && g_media.stop_calls <= 1U);
        assert(g_asm.pump_stops == g_asm.pump_starts && g_asm.pump_stops <= 1U);
        if (g_cloud.call_cancel_calls || g_cloud.call_hangup_calls || g_cloud.call_reject_calls) abort();
        finish_call_end();
    }
}

static bool dial_completed(void) { return call_idle() || g_cloud.rtc_start_calls != 0U; }

static void test_early_device_terminal(void)
{
    static const struct {
        xiaotai_cloud_service_signal_kind kind;
        uint8_t reason;
    } cases[] = {
        {XIAOTAI_CLOUD_SERVICE_CALL_REJECT, XIAOTAI_UI_PEER_REJECT},
        {XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_PEER_CANCEL},
        {XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, XIAOTAI_UI_PEER_HANGUP},
        {XIAOTAI_CLOUD_SERVICE_CALL_REJECT, XIAOTAI_UI_REASON_NONE},
        {XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, XIAOTAI_UI_LOCAL_HANGUP},
        {XIAOTAI_CLOUD_SERVICE_CALL_REJECT, XIAOTAI_UI_CLOUD_FAILED},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        boot_call_end(5000U);
        const uint8_t reason = cases[i].reason;
        const bool local = reason == XIAOTAI_UI_LOCAL_HANGUP;
        if (reason == XIAOTAI_UI_CLOUD_FAILED) g_cloud.call_request_err = XIAOTAI_FAIL;
        pause_at = CALL_REQUEST;
        post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        assert(xiaotai_signal_take(&view_entered, 1000U));
        const uint64_t gen = snap_now().call.generation;
        xiaotai_cloud_service_call_signal sig = {
            .online_generation = 2U, .kind = cases[i].kind, .room_id = "out-room-1"};
        assert(!xiaotai_live_feed_call_signal(&sig)); /* different online generation */
        sig.online_generation = 1U;
        xiaotai_cloud_service_call_signal other = sig;
        live_copy_utf8(other.room_id, sizeof other.room_id, "out-room-10");
        assert(!xiaotai_live_feed_call_signal(&other));
        if (reason != XIAOTAI_UI_REASON_NONE) {
            /* notify and cmd have already converged to the same public signal. */
            assert(!xiaotai_live_feed_call_signal(&sig));
            assert(!xiaotai_live_feed_call_signal(&sig));
            sig.kind = XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL;
            assert(!xiaotai_live_feed_call_signal(&sig)); /* first reason wins */
            for (unsigned n = 0; n < LIVE_DIAL_END_CAP; ++n)
                assert(!xiaotai_live_feed_call_signal(&other));
        }
        /* Fence the owner while the platform is still blocked, not after it replies. */
        assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 1000U));
        assert(call_dialing() && !snap_now().recent_calls_count && !g_cloud.rtc_start_calls);
        if (local) {
            post_owner(XIAOTAI_UI_HANGUP, gen);
            assert(call_idle() && snap_now().call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
        }
        platform_answers();
        assert(wait_until(dial_completed, 1000U));
        assert(!xiaotai_live_wait_workers_idle(1000U));
        assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 1000U));
        if (reason == XIAOTAI_UI_REASON_NONE) {
            assert(call_dialing() && g_cloud.rtc_start_calls == 1U && !g_cloud.call_cancel_calls);
            assert(!xiaotai_live_feed_call_signal(&sig));
            assert(wait_until(call_idle, 1000U));
        } else {
            const xiaotai_ui_snapshot_t end = snap_now();
            assert(end.call.state == XIAOTAI_UI_CALL_IDLE && end.call.end_reason == reason);
            assert(end.recent_calls_count == 1U && xiaotai_lease_idle());
            assert(!g_cloud.rtc_start_calls && !g_cloud.rtc_idle_calls && !g_media.prepare_calls);
            assert(!g_cloud.call_hangup_calls && !g_cloud.call_reject_calls);
            if (g_cloud.call_cancel_calls) abort(); /* Even a late room already ended on the platform. */
            assert(!xiaotai_live_feed_call_signal(&sig));
            assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 1000U));
            assert(snap_now().recent_calls_revision == end.recent_calls_revision);
            if (local) {
                /* The fixture reuses the same room. An old pending end cannot kill this dial. */
                post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
                assert(wait_until(dial_completed, 1000U));
                assert(call_dialing() && snap_now().call.generation != gen && g_cloud.rtc_start_calls == 1U);
            }
        }
        finish_call_end();
    }
}

/* Keep HTTP blocked until the owner has ended the old call and accepted a new ring. */
static void test_call_http_races(void)
{
    for (unsigned i = 0; i < 5U; ++i) {
        const bool incoming = i < 3U;
        const bool timeout = i == 2U || i == 4U;
        boot_call_end(timeout ? 150U : 5000U);
        if (timeout && !incoming) {
            live_lock_acquire();
            g_live.config.ring_timeout_ms = 150U;
            live_lock_release();
        }
        pause_at = incoming ? CALL_INFO : CALL_REQUEST;
        if (incoming) post_owner(XIAOTAI_UI_ANSWER, ring_from("old"));
        else post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        assert(xiaotai_signal_take(&view_entered, 1000U));
        const uint64_t old = snap_now().call.generation;
        if (i == 3U) {
            /* The outgoing room is still unknown: two empty IDs must not match. */
            xiaotai_cloud_service_call_signal empty = {.online_generation = 1U};
            empty.kind = XIAOTAI_CLOUD_SERVICE_CALL_REJECT;
            assert(!xiaotai_live_feed_call_signal(&empty));
            empty.kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL;
            assert(!xiaotai_live_feed_call_signal(&empty));
            empty.kind = XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL;
            assert(!xiaotai_live_feed_call_signal(&empty));
            assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 1000U));
            assert(call_dialing() && !snap_now().recent_calls_count);
        }
        if (i == 1U) {
            const xiaotai_cloud_service_call_signal cancel = {
                .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL,
                .caller_id = "peer", .room_id = "old"};
            assert(!xiaotai_live_feed_call_signal(&cancel));
        } else if (!timeout) {
            post_owner(XIAOTAI_UI_HANGUP, old);
        }
        const uint8_t reason = timeout ? XIAOTAI_UI_ANSWER_TIMEOUT :
                               i == 1U ? XIAOTAI_UI_PEER_CANCEL : XIAOTAI_UI_LOCAL_HANGUP;
        assert(wait_until(call_idle, 1000U) && snap_now().call.end_reason == reason);
        const uint64_t next = ring_from("next");
        assert(next != old);
        if (i == 0U) {
            for (unsigned n = 0; n < 500 && !g_cloud.hangup_waiting && !g_cloud.call_reject_calls; ++n)
                xiaotai_delay_ms(2U);
            assert(g_cloud.info_inflight && g_cloud.hangup_waiting);
            assert(!g_cloud.call_hangup_calls && !g_cloud.call_reject_calls);
        }
        platform_answers();
        settle();
        assert(!g_cloud.rtc_idle_calls);
        assert(!g_cloud.rtc_start_calls && g_cloud.call_cancel_calls == (incoming ? 0U : 1U));
        if (!timeout) {
            assert(!g_cloud.call_reject_calls && g_cloud.call_hangup_calls == (i == 0U ? 1U : 0U));
            if (i == 0U) assert(g_cloud.call_info_calls == 1U && !strcmp(g_cloud.last_hangup_room, "old"));
        }
        assert(snap_now().call.generation == next && snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
        finish_call_end();
    }
}

static void test_answer_hangup_before_connected(void)
{
    /* The last call still holds its lease and its END notice is in flight. */
    boot_call_end(5000U);
    const uint64_t old = talk_with("previous");
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, old, XIAOTAI_UI_LOCAL_HANGUP);
    const uint64_t next = ring_from("waiting");
    post_owner(XIAOTAI_UI_ANSWER, next);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING && live_flag(&g_live.call.lease_retry));
    post_owner(XIAOTAI_UI_HANGUP, next);
    assert(call_idle() && snap_now().call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    live_lock_acquire();
    assert(g_live.call.notice_count == 2U && g_live_variant.notices[1].lane == LIVE_NOTICE_END);
    assert(!strcmp(g_live_variant.notices[1].room, "waiting"));
    live_lock_release();
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    platform_answers();
    settle();
    assert(g_cloud.call_hangup_calls == 1U && g_cloud.call_reject_calls == 1U && !g_cloud.call_cancel_calls);
    assert(!strcmp(g_cloud.last_rejected_room, "waiting") && g_cloud.call_info_calls == 1U);
    finish_call_end();

    /* Access is available, but RTC has not reported CONNECTED. */
    boot_call_end(5000U);
    g_cloud.auto_rtc_connect = false;
    const uint64_t gen = ring_from("connecting");
    view_post(XIAOTAI_UI_ANSWER, gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING && !snap_now().call.cloud_connected);
    assert(g_cloud.call_info_calls == 1U && g_cloud.rtc_start_calls == 1U);
    assert(!g_cloud.rtc_connect_calls);
    view_post(XIAOTAI_UI_HANGUP, gen);
    assert(call_idle() && snap_now().call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    assert(g_cloud.call_hangup_calls == 1U && !strcmp(g_cloud.last_hangup_room, "connecting"));
    assert(!g_cloud.call_reject_calls && !g_cloud.call_cancel_calls && g_cloud.rtc_idle_calls == 1U);
    finish_call_end();

    /* #822: the platform accepted connect, but CONNECTED has not reached the owner. */
    boot_call_end(5000U);
    g_cloud.auto_rtc_connect = false;
    const uint64_t fast = ring_from("fast");
    view_post(XIAOTAI_UI_ANSWER, fast);
    const xiaotai_cloud_service_rtc_event ready = {
        .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY};
    assert(!xiaotai_live_feed_rtc_event(&ready));
    assert(!xiaotai_live_feed_rtc_event(&ready)); /* Duplicate readiness cannot submit a second answer. */
    settle();
    assert(g_cloud.rtc_connect_calls == 1U && !snap_now().call.cloud_connected);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    g_cloud.hangup_busy = 2U;
    post_owner(XIAOTAI_UI_HANGUP, fast);
    assert(call_idle() && snap_now().call.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    assert(wait_until(hung_up, 1000U) && !g_cloud.hangup_busy);
    settle();
    assert(g_cloud.call_hangup_calls == 1U && !g_cloud.call_reject_calls);
    assert(!strcmp(g_cloud.last_hangup_room, "fast"));
    assert(!g_cloud.call_cancel_calls && g_cloud.rtc_idle_calls == 1U);
    finish_call_end();

    boot_env(5000U, 5000U);
    install_extensions(&g_cloud);
    g_cloud.auto_rtc_connect = false;
    wx_reply(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0U, 19U, false);
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING && !snap_now().call.cloud_connected);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(call_idle() && wx_reject_count == 1U);
    assert(!g_cloud.call_reject_calls && !g_cloud.call_hangup_calls && !g_cloud.call_cancel_calls);
}

/* Ending a call is local first: a platform that is slow to answer may not keep
 * the call on screen, the microphone open, or the next call from ringing. */
static void test_call_end_slow_platform(void)
{
    boot_call_end(5000U);

    /* Hangup: sound stops at once, the call is on record and the next one rings. */
    uint64_t gen = talk_with("slow-1");
    view_post(XIAOTAI_UI_CALL_MIC_TOGGLE, gen);
    assert(snap_now().call_mic_muted);
    const unsigned stops = g_media.stop_calls, pumps = g_asm.pump_stops;
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, gen, XIAOTAI_UI_LOCAL_HANGUP);
    assert(g_media.stop_calls == stops + 1U && g_asm.pump_stops == pumps + 1U && !g_cloud.call_hangup_calls);
    xiaotai_ui_snapshot_t s = snap_now();
    xiaotai_ui_recent_call_t last = {0};
    assert(!s.call_mic_muted && s.recent_calls_count == 1U);
    assert(!xiaotai_ui_recent_call(s.recent_calls_revision, 0U, &last));
    assert(last.direction == XIAOTAI_UI_CALL_DIR_INCOMING && last.end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    gen = ring_from("slow-2");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    const uint64_t dial_mask = (UINT64_C(1) << XIAOTAI_UI_DIAL) | (UINT64_C(1) << XIAOTAI_UI_VIDEO_DIAL) |
        (UINT64_C(1) << XIAOTAI_UI_DEVICE_VIDEO_SENDONLY) | (UINT64_C(1) << XIAOTAI_UI_DEVICE_VIDEO_SENDRECV);
    assert(!(snap_now().actions & dial_mask));
    /* The platform drops the call token with the old call, so the new one waits
     * for it. The screen shows the answer at once. */
    const unsigned infos = g_cloud.call_info_calls;
    post_owner(XIAOTAI_UI_ANSWER, gen);
    assert(wait_until(answer_waits, 1000U));
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING && g_cloud.call_info_calls == infos);
    g_cloud.call_info_busy_once = true;
    platform_answers();
    assert(wait_for_call_state(gen, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_cloud.call_hangup_calls == 1U && g_cloud.call_info_calls == infos + 2U);
    assert(snap_now().recent_calls_count == 1U);

    /* Telling a second caller "busy" does not hold up the hangup. */
    g_cloud.call_hangup_calls = 0U;
    pause_at = CALL_REJECT;
    (void)ring_from("slow-3");
    assert(xiaotai_signal_take(&view_entered, 1000U));
    g_cloud.hangup_busy = 2U; /* a passing BUSY is retried, not lost */
    post_owner(XIAOTAI_UI_HANGUP, gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    assert(wait_until(hung_up, 1000U) && !g_cloud.call_reject_calls && !g_cloud.hangup_busy);
    platform_answers();
    settle();
    assert(g_cloud.call_reject_calls == 1U && g_cloud.call_hangup_calls == 1U);

    /* Reject. */
    gen = ring_from("slow-4");
    end_while_platform_waits(CALL_REJECT, XIAOTAI_UI_REJECT, gen, XIAOTAI_UI_LOCAL_REJECT);
    platform_answers();
    settle();
    assert(g_cloud.call_reject_calls == 2U && !strcmp(g_cloud.last_rejected_room, "slow-4"));

    /* Cancel, then dial again: the second call goes out once the first is cancelled. */
    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_DIALING);
    end_while_platform_waits(CALL_CANCEL, XIAOTAI_UI_HANGUP, snap_now().call.generation, XIAOTAI_UI_LOCAL_HANGUP);
    g_cloud.last_dial_peer[0] = '\0';
    post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && !g_cloud.last_dial_peer[0]);
    platform_answers();
    assert(wait_until(call_dialing, 1000U) && g_cloud.call_cancel_calls == 1U);
    settle(); /* DIALING now precedes the room id needed by the notice worker. */
    assert(!strcmp(g_cloud.last_dial_peer, "peer"));

    /* No room for another stack: the drain timer retries, never the shared worker. */
    atomic_store(&s_fail_notice_create, true);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && g_cloud.call_cancel_calls == 1U);
    atomic_store(&s_fail_notice_create, false);
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(wait_until(call_dialing, 1000U));
    settle();
    assert(g_cloud.call_cancel_calls == 2U);

    /* Not even for that one: everything on this device goes on, and the platform
     * hears about both calls when memory is back. */
    atomic_store(&s_fail_notice_create, true);
    atomic_store(&s_fail_worker_create, true);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    gen = ring_from("no-memory");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
    view_post(XIAOTAI_UI_REJECT, gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
    xiaotai_ui_request_t volume = make_req(XIAOTAI_UI_SET_OUTPUT, 0);
    volume.value = 30U;
    assert(xiaotai_ui_post(&volume) == XIAOTAI_OK);
    xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
    assert(snap_now().volume_percent == 30U);
    assert(g_cloud.call_cancel_calls == 2U && g_cloud.call_reject_calls == 2U);
    atomic_store(&s_fail_worker_create, false);
    atomic_store(&s_fail_notice_create, false);
    const int64_t until = xiaotai_time_us() + 1000000;
    while ((g_cloud.call_cancel_calls != 3U || g_cloud.call_reject_calls != 3U) && xiaotai_time_us() < until) {
        xiaotai_delay_ms(2U);
    }
    settle();
    assert(g_cloud.call_cancel_calls == 3U && g_cloud.call_reject_calls == 3U);
    assert(!strcmp(g_cloud.last_rejected_room, "no-memory"));

    finish_call_end();
    puts("  [pass] call_end_slow_platform");
}

static void turn_away_slowly(const char *room)
{
    const uint64_t gen = ring_from(room);
    pause_at = CALL_REJECT;
    post_owner(XIAOTAI_UI_REJECT, gen);
    assert(xiaotai_signal_take(&view_entered, 1000U));
}

/* A reject has a slot of its own and leaves the access token alone, so a platform
 * that is slow to take it holds up neither a call nor any other session. */
static void test_call_end_slow_reject(void)
{
    boot_call_end(5000U);
    const uint64_t gen = ring_from("main");
    pause_at = CALL_REJECT;
    (void)ring_from("other-1");
    assert(xiaotai_signal_take(&view_entered, 1000U));
    post_owner(XIAOTAI_UI_ANSWER, gen);
    (void)ring_from("other-2");
    (void)ring_from("other-3");
    assert(wait_until(call_talking, 1000U) && !g_cloud.call_reject_calls);
    platform_answers();
    settle();
    assert(g_cloud.call_reject_calls == 3U && !strcmp(g_cloud.last_rejected_room, "other-3"));
    view_post(XIAOTAI_UI_HANGUP, gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE);

    /* AI: the next round, the stop and a new session. */
    view_post(XIAOTAI_UI_AI_START, 0U);
    assert(wait_until(ai_active, 1000U));
    turn_away_slowly("ai-caller");
    g_cloud.rtc_cmd_calls = 0U;
    post_owner(XIAOTAI_UI_AI_SUBMIT, snap_now().ai.generation);
    assert(wait_until(command_sent, 1000U));
    post_owner(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    assert(wait_until(xiaotai_lease_idle, 1000U));
    post_owner(XIAOTAI_UI_AI_START, 0U);
    assert(wait_until(ai_active, 1000U) && g_cloud.call_reject_calls == 3U);
    platform_answers();
    settle();
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);

    /* Intercom: push to talk. */
    view_post(XIAOTAI_UI_ROOM_JOIN, 0U);
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);
    turn_away_slowly("room-caller");
    g_cloud.rtc_cmd_calls = 0U;
    post_owner(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
    assert(wait_until(command_sent, 1000U) && g_cloud.call_reject_calls == 4U);
    platform_answers();
    settle();
    view_post(XIAOTAI_UI_ROOM_LEAVE, snap_now().room.generation);

    /* A view. */
    turn_away_slowly("view-caller");
    post_owner(XIAOTAI_UI_VIEW_OPEN, 0U);
    assert(wait_until(view_active, 1000U) && g_cloud.call_reject_calls == 5U);
    platform_answers();
    settle();
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(g_cloud.call_reject_calls == 6U);

    finish_call_end();
    puts("  [pass] call_end_slow_reject");
}

static void hang_up_slowly(const char *room)
{
    const uint64_t gen = talk_with(room);
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, gen, XIAOTAI_UI_LOCAL_HANGUP);
    g_cloud.last_dial_peer[0] = '\0';
}

static void dial_never_goes_out(void)
{
    platform_answers();
    assert(wait_until(nothing_held, 1000U));
    settle();
    assert(!g_cloud.last_dial_peer[0] && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);
}

static void stop_drain_timer(void *ctx)
{
    (void)ctx;
    live_lock_acquire();
    assert(g_live.drain_timer_id != 0U);
    xiaotai_timer_cancel(g_live.drain_timer_id); /* the id stays, so no other one starts */
    live_lock_release();
}

/* A start that waits for the platform is invisible: it goes out only if nothing
 * else happened since, and never late. */
static void test_call_end_held_start(void)
{
    boot_call_end(5000U);
    const uint64_t book = snap_now().contacts_generation;

    /* A chat started and stopped meanwhile. */
    hang_up_slowly("held-ai");
    post_owner(XIAOTAI_UI_DIAL, book);
    post_owner(XIAOTAI_UI_AI_START, 0);
    post_owner(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);
    dial_never_goes_out();

    /* Another call came: turned away by the user, or given up by its caller. */
    hang_up_slowly("held-reject");
    post_owner(XIAOTAI_UI_DIAL, book);
    post_owner(XIAOTAI_UI_REJECT, ring_from("held-reject-2"));
    dial_never_goes_out();

    hang_up_slowly("held-cancel");
    post_owner(XIAOTAI_UI_DIAL, book);
    (void)ring_from("held-cancel-2");
    const xiaotai_cloud_service_call_signal gone = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, .room_id = "held-cancel-2", .caller_id = "peer"};
    assert(xiaotai_live_feed_call_signal(&gone) == XIAOTAI_OK);
    dial_never_goes_out();

    /* Too late: the user is told instead. */
    hang_up_slowly("held-late");
    post_owner(XIAOTAI_UI_DIAL, book);
    const uint64_t last = snap_now().call.generation;
    live_lock_acquire();
    assert(g_live.held_start.deadline_us - xiaotai_time_us() > 3000000);
    g_live.held_start.deadline_us = xiaotai_time_us() + 50000;
    live_lock_release();
    assert(wait_until(dial_failed, 1000U) && snap_now().call.generation != last);
    dial_never_goes_out();

    /* Without a WeChat contact the shortcut only explains how to add one, at once. */
    hang_up_slowly("held-guide");
    post_owner(XIAOTAI_UI_WECHAT_VIDEO_DIAL, book);
    assert(guide_shown() && !start_held());
    platform_answers();
    settle();

    /* It goes out as soon as the platform has heard, not with the next timer. */
    hang_up_slowly("held-wake");
    post_owner(XIAOTAI_UI_DIAL, book);
    assert(start_held() && xiaotai_run(stop_drain_timer, NULL) == XIAOTAI_OK);
    platform_answers();
    assert(wait_until(nothing_held, 1000U));
    settle();
    assert(!strcmp(g_cloud.last_dial_peer, "peer"));
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);

    /* Turning the volume is not a change of mind. */
    hang_up_slowly("held-volume");
    post_owner(XIAOTAI_UI_DIAL, book);
    xiaotai_ui_request_t volume = make_req(XIAOTAI_UI_SET_OUTPUT, 0);
    volume.value = 30U;
    assert(xiaotai_ui_post(&volume) == XIAOTAI_OK);
    volume = make_req(XIAOTAI_UI_SETTING_SET, 0);
    volume.muted = XIAOTAI_UI_SETTING_VOLUME;
    volume.value = 40U;
    assert(xiaotai_ui_post(&volume) == XIAOTAI_OK);
    platform_answers();
    assert(wait_until(nothing_held, 1000U));
    settle();
    assert(!strcmp(g_cloud.last_dial_peer, "peer"));
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);

    /* The last call cannot give its RTC back yet. The next one is answered on
     * screen and goes on when it can. */
    const uint64_t old = talk_with("held-old");
    g_cloud.simulate_business_slot = true;
    atomic_store(&g_cloud.slot_occupied, true);
    atomic_store(&g_cloud.business_held, true);
    post_owner(XIAOTAI_UI_HANGUP, old);
    const uint64_t next = ring_from("held-next");
    const unsigned infos = g_cloud.call_info_calls;
    post_owner(XIAOTAI_UI_ANSWER, next);
    xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING && g_cloud.call_info_calls == infos);
    atomic_store(&g_cloud.business_held, false);
    assert(wait_for_call_state(next, XIAOTAI_UI_CALL_TALKING, 2000U).call.state == XIAOTAI_UI_CALL_TALKING);
    g_cloud.simulate_business_slot = false;

    /* The worker is stuck in a subscription: the platform hears about the hangup all the same. */
    assert(!xiaotai_signal_init(&g_cloud.sub_audio_entered) && !xiaotai_signal_init(&g_cloud.sub_audio_release));
    view_post(XIAOTAI_UI_HANGUP, next);
    g_cloud.sub_audio_sigs_ready = g_cloud.block_sub_audio = true;
    const uint64_t busy = ring_from("held-subscribing");
    post_owner(XIAOTAI_UI_ANSWER, busy);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 1500U));
    assert(snap_now().call.cloud_connected && snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
    const unsigned rejects_before = g_cloud.call_reject_calls;
    g_cloud.block_sub_audio = false;
    g_cloud.call_hangup_calls = 0U;
    post_owner(XIAOTAI_UI_HANGUP, busy);
    assert(wait_until(hung_up, 1000U));
    assert(g_cloud.call_hangup_calls == 1U && g_cloud.call_reject_calls == rejects_before);
    const uint64_t behind = ring_from("held-behind");
    post_owner(XIAOTAI_UI_ANSWER, behind);
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    assert(wait_for_call_state(behind, XIAOTAI_UI_CALL_TALKING, 2000U).call.state == XIAOTAI_UI_CALL_TALKING);
    view_post(XIAOTAI_UI_HANGUP, behind);

    /* A view does not open while the worker is in there, so it waits for that, too. */
    g_cloud.block_sub_audio = true;
    const uint64_t stuck = ring_from("held-view");
    post_owner(XIAOTAI_UI_ANSWER, stuck);
    assert(xiaotai_signal_take(&g_cloud.sub_audio_entered, 1500U));
    g_cloud.block_sub_audio = false;
    g_cloud.call_hangup_calls = 0U;
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, stuck, XIAOTAI_UI_LOCAL_HANGUP);
    post_owner(XIAOTAI_UI_VIEW_OPEN, 0);
    platform_answers();
    assert(wait_until(hung_up, 1000U));
    xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
    assert(!view_open());
    xiaotai_signal_give(&g_cloud.sub_audio_release);
    assert(wait_until(view_active, 1000U));
    settle();
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    const uint64_t again = talk_with("held-again");
    g_cloud.sub_audio_sigs_ready = false;
    xiaotai_signal_deinit(&g_cloud.sub_audio_entered);
    xiaotai_signal_deinit(&g_cloud.sub_audio_release);

    /* AI shows at once that it connects, and asks for access after the notice. */
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, again, XIAOTAI_UI_LOCAL_HANGUP);
    const unsigned accesses = g_cloud.ai_access_calls;
    post_owner(XIAOTAI_UI_AI_START, 0);
    xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_CONNECTING && g_cloud.ai_access_calls == accesses);
    platform_answers();
    assert(wait_until(ai_active, 2000U) && snap_now().last_failures == 0U);
    view_post(XIAOTAI_UI_AI_STOP, snap_now().ai.generation);

    /* The Wi-Fi goes: whatever waited is gone, and a dial says that it failed. */
    hang_up_slowly("held-wifi");
    post_owner(XIAOTAI_UI_DIAL, book);
    assert(start_held() && !dial_failed());
    g_asm.net.online = false;
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK);
    assert(wait_until(dial_failed, 1000U) && nothing_held());
    g_asm.net.online = true;
    assert(xiaotai_live_refresh_net_snapshot() == XIAOTAI_OK && !xiaotai_live_set_online(true, 1U));
    dial_never_goes_out();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);

    /* And a new login. */
    hang_up_slowly("held-offline");
    const unsigned rooms = g_cloud.room_create_calls + g_cloud.room_join_calls;
    xiaotai_ui_request_t invited = make_req(XIAOTAI_UI_ROOM_JOIN_INVITE, 0);
    memcpy(invited.invite.code, "654321", 7);
    assert(xiaotai_ui_post(&invited) == XIAOTAI_OK);
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_settled, 1000U));
    assert(start_held() && held_invite());
    assert(!xiaotai_live_set_online(false, 0U) && !held_invite() && !xiaotai_live_set_online(true, 2U));
    assert(wait_until(nothing_held, 1000U));
    dial_never_goes_out();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_IDLE);
    assert(g_cloud.room_create_calls + g_cloud.room_join_calls == rooms);

    /* A reset does not sit out the BUSY retries. */
    assert(!xiaotai_live_set_online(false, 0U) && !xiaotai_live_set_online(true, 1U));
    const uint64_t final = talk_with("held-reset");
    g_cloud.hangup_busy = 1000000U;
    post_owner(XIAOTAI_UI_HANGUP, final);
    atomic_store(&g_p0_3_reset_done, false);
    const int64_t from = xiaotai_time_us();
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "held_reset", .entry = p0_3_reset_thread, .arg = NULL,
        .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &task) == XIAOTAI_OK);
    while (!atomic_load(&g_p0_3_reset_done) && xiaotai_time_us() - from < 3000000) xiaotai_delay_ms(5U);
    assert(atomic_load(&g_p0_3_reset_done) && xiaotai_time_us() - from < 1000000);

    finish_call_end();
    puts("  [pass] call_end_held_start");
}

/* The next call is answered on screen while the platform still hears about the
 * last one. It can end there like any other call. */
static void test_call_end_next_call(void)
{
    boot_call_end(400U);

    /* Given up by its caller. */
    hang_up_slowly("next-cancel");
    const unsigned infos = g_cloud.call_info_calls;
    post_owner(XIAOTAI_UI_ANSWER, ring_from("next-cancel-2"));
    assert(wait_until(answer_waits, 1000U));
    const xiaotai_cloud_service_call_signal gone = {
        .online_generation = 1U, .kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, .room_id = "next-cancel-2", .caller_id = "peer"};
    assert(xiaotai_live_feed_call_signal(&gone) == XIAOTAI_OK);
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_settled, 1000U));
    assert(snap_now().call.state == XIAOTAI_UI_CALL_IDLE && snap_now().call.end_reason == XIAOTAI_UI_PEER_CANCEL);
    platform_answers();
    settle();
    assert(g_cloud.call_info_calls == infos && !answer_waits());

    /* The platform takes too long. */
    hang_up_slowly("next-late");
    const unsigned late_infos = g_cloud.call_info_calls;
    post_owner(XIAOTAI_UI_ANSWER, ring_from("next-late-2"));
    assert(wait_until(call_timed_out, 1500U));
    platform_answers();
    settle();
    assert(g_cloud.call_info_calls == late_infos && snap_now().call.state == XIAOTAI_UI_CALL_IDLE);

    /* A third caller is turned away, and the second one gets through. */
    hang_up_slowly("next-third");
    const uint64_t second = ring_from("next-second");
    post_owner(XIAOTAI_UI_ANSWER, second);
    const unsigned rejects = g_cloud.call_reject_calls;
    (void)ring_from("next-third-2");
    assert(snap_now().call.generation == second && snap_now().call.busy_rejects == 1U);
    platform_answers();
    assert(wait_for_call_state(second, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);
    assert(g_cloud.call_reject_calls == rejects + 1U && !strcmp(g_cloud.last_rejected_room, "next-third-2"));
    view_post(XIAOTAI_UI_HANGUP, second);

    finish_call_end();
    puts("  [pass] call_end_next_call");
}

/* The last call holds the link until its RTC is closed, and that can come after the
 * platform has answered. Every start waits for it, pressed before or after. */
static void test_call_end_link_still_held(void)
{
    static const uint8_t actions[] = {XIAOTAI_UI_AI_START,  XIAOTAI_UI_DIAL,      XIAOTAI_UI_VIDEO_DIAL,
                                      XIAOTAI_UI_VIEW_OPEN, XIAOTAI_UI_ROOM_JOIN, XIAOTAI_UI_ROOM_CREATE_OPEN};
    for (unsigned i = 0U; i < 2U * sizeof actions; ++i) {
        const uint8_t action = actions[i / 2U];
        const bool after = i % 2U;
        printf("  start action=%u %s the platform answered\n", (unsigned)action, after ? "after" : "before");
        fflush(stdout);
        boot_call_end(5000U);
        const uint64_t arg = action == XIAOTAI_UI_DIAL || action == XIAOTAI_UI_VIDEO_DIAL
                                 ? snap_now().contacts_generation : 0U;
        g_cloud.simulate_business_slot = true;
        const uint64_t gen = talk_with("link-held");
        atomic_store(&g_cloud.business_held, true); /* closing the RTC meets BUSY */
        end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, gen, XIAOTAI_UI_LOCAL_HANGUP);
        if (!after) post_owner(action, arg);
        platform_answers();
        assert(wait_until(hung_up, 1000U));
        assert(xiaotai_live_wait_workers_idle(1000U) == XIAOTAI_OK);
        if (after) post_owner(action, arg);
        xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
        assert(snap_now().last_failures == 0U && snap_now().call.generation == gen);
        atomic_store(&g_cloud.business_held, false);
        assert(wait_until(action == XIAOTAI_UI_AI_START    ? ai_active
                          : action == XIAOTAI_UI_VIEW_OPEN ? view_active
                          : arg                            ? call_dialing
                                                           : room_open, 1500U));
        assert(snap_now().last_failures == 0U);
        finish_call_end();
    }
    puts("  [pass] call_end_link_still_held");
}

static void hang_up_unwatched(uint64_t gen)
{
    g_cloud.auto_rtc_connect = false; /* the listener finds no viewer */
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, gen, XIAOTAI_UI_LOCAL_HANGUP);
    assert(!listening());
}

/* A bound device listens for viewers when no session is open. After a call that
 * comes second to the platform hearing about it, and to what the user asks next. */
static void test_call_end_while_listening(void)
{
    const xiaotai_ui_binding_t bound = {.state = (uint8_t)XIAOTAI_UI_BOUND, .delivery = XIAOTAI_UI_DELIVERY_CONFIRMED};
    boot_call_end(5000U);
    g_cloud.auto_rtc_connect = false;
    assert(!xiaotai_live_set_binding(&bound));
    settle();
    assert(listening());

    g_cloud.auto_rtc_connect = true;
    hang_up_unwatched(talk_with("listen-again"));
    const unsigned starts = g_cloud.rtc_start_calls;
    xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
    assert(!listening() && g_cloud.rtc_start_calls == starts);
    platform_answers();
    assert(wait_until(listening, 1000U));

    g_cloud.auto_rtc_connect = true;
    hang_up_unwatched(talk_with("listen-dial"));
    g_cloud.last_dial_peer[0] = '\0';
    post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(!g_cloud.last_dial_peer[0]);
    platform_answers();
    assert(wait_until(call_dialing, 1000U));
    settle();
    assert(!strcmp(g_cloud.last_dial_peer, "peer") && !listening());
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(wait_until(listening, 1000U));

    g_cloud.auto_rtc_connect = true;
    hang_up_unwatched(talk_with("listen-answer"));
    const uint64_t next = ring_from("listen-next");
    post_owner(XIAOTAI_UI_ANSWER, next);
    g_cloud.auto_rtc_connect = true;
    platform_answers();
    assert(wait_for_call_state(next, XIAOTAI_UI_CALL_TALKING, 1000U).call.state == XIAOTAI_UI_CALL_TALKING);

    hang_up_unwatched(next);
    post_owner(XIAOTAI_UI_VIEW_OPEN, 0);
    assert(!view_open());
    platform_answers();
    assert(wait_until(view_open, 1000U));
    settle();
    assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    assert(wait_until(listening, 1000U));

    finish_call_end();
    puts("  [pass] call_end_while_listening");
}

static atomic_uint s_system_runs;

static xiaotai_err_t system_runs(void *ctx)
{
    (void)ctx;
    atomic_fetch_add(&s_system_runs, 1U);
    return XIAOTAI_OK;
}

static bool system_ran(void) { return atomic_load(&s_system_runs) != 0U; }

static void boot_system_action(void)
{
    const xiaotai_live_system_hooks_t hooks = {.reprovision = system_runs, .factory_reset = system_runs};
    boot_call_end(5000U);
    xiaotai_live_set_system_hooks(&hooks);
    atomic_store(&s_system_runs, 0U);
}

static void owner_timer(void *ctx)
{
    uint32_t timer;
    assert(!xiaotai_timer_start(10U, on_settled, ctx, &timer));
}

static void wx_during_http(uint8_t kind, uint64_t ref)
{
    xiaotai_cloud_service_voip_signal sig = {.online_gen = 1, .kind = kind, .ref = {{1, ref}}};
    assert(!xiaotai_run(wx_job, &sig));
    assert(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 500));
}

static void test_reject_overlap(void)
{
    for (unsigned cancel = 0; cancel < 2; ++cancel) {
        boot_system_action();
        install_extensions(&g_cloud);
        rejected_refs = 0U;
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 70);
        wx_during_http(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 71);
        assert(xiaotai_signal_take(&view_entered, 1000));
        wx_during_http(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 72);
        /* Cloud releases A before HTTP returns to live, with or without a terminal signal. */
        if (cancel) wx_during_http(XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED, 71);
        wx_during_http(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 73);
        xiaotai_signal_give(&view_resume);
        settle();
        assert(rejected_refs == 7U && wx_reject_count == 3U);
        finish_call_end();
    }
}

static void test_reject_deadline(void)
{
    boot_system_action();
    install_extensions(&g_cloud);
    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 70);
    reject_busy = 10000U;
    wx_during_http(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 72);
    live_lock_acquire();
    assert(g_live.call.notice_running[LIVE_NOTICE_REJECT] && !g_live.drain_timer_id);
    assert(g_sess.reject_pending[0].session && g_sess.reject_deadline_us[0] > xiaotai_time_us());
    g_sess.reject_deadline_us[0] = xiaotai_time_us() - 1;
    live_lock_release();
    assert(!xiaotai_live_wait_workers_idle(1000U));
    live_lock_acquire();
    assert(!live_sess_has_voip_rejection_locked() && !wx_reject_count);
    live_lock_release();
    reject_busy = 0;
    finish_call_end();
}

static void test_reject_system(void)
{
    static const uint8_t actions[] = {XIAOTAI_UI_FACTORY_RESET, XIAOTAI_UI_REPROVISION};
    for (unsigned i = 0; i < sizeof actions; ++i) {
        boot_system_action();
        install_extensions(&g_cloud);
        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0, 71);
        /* Reprovision becomes available once the local ring has closed. */
        if (actions[i] == XIAOTAI_UI_REPROVISION)
            post_owner(XIAOTAI_UI_REJECT, snap_now().call.generation);
        post_owner(actions[i], 0U);
        assert(xiaotai_signal_take(&view_entered, 1000));
        assert(!xiaotai_run(owner_timer, NULL) && xiaotai_signal_take(&s_settled, 500));
        assert(!system_ran());
        xiaotai_signal_give(&view_resume);
        assert(wait_until(system_ran, 1000U) && wx_reject_count == 1U);
        finish_call_end();
    }
}

/* Setting up the network again and a factory reset let the platform hear first,
 * for as long as they wait for anything else, and end a running call for it, too. */
static void test_call_end_system_action(void)
{
    static const uint8_t actions[] = {XIAOTAI_UI_REPROVISION, XIAOTAI_UI_FACTORY_RESET};
    for (unsigned i = 0U; i < sizeof actions; ++i) {
        boot_system_action();
        hang_up_slowly("system-1");
        post_owner(actions[i], 0U);
        /* A caller meanwhile is turned away without waiting for either. */
        (void)ring_from("system-2");
        const int64_t until = xiaotai_time_us() + 1000000;
        while (!g_cloud.call_reject_calls && xiaotai_time_us() < until) xiaotai_delay_ms(2U);
        assert(g_cloud.call_reject_calls == 1U);
        xiaotai_delay_ms(2U * LIVE_RTC_DRAIN_RETRY_MS);
        assert(!system_ran() && !g_cloud.call_hangup_calls);
        platform_answers();
        assert(wait_until(system_ran, 1000U) && g_cloud.call_hangup_calls == 1U);
        finish_call_end();

        /* The platform never answers. */
        boot_system_action();
        hang_up_slowly("system-3");
        post_owner(actions[i], 0U);
        live_lock_acquire();
        assert(g_live.sys_pending_deadline_us - xiaotai_time_us() < 3000000);
        g_live.sys_pending_deadline_us = xiaotai_time_us() + 100000;
        live_lock_release();
        assert(wait_until(system_ran, 1000U) && !g_cloud.call_hangup_calls);
        platform_answers();
        finish_call_end();
    }

    /* A factory reset in the middle of a call. */
    boot_system_action();
    (void)talk_with("system-talking");
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_FACTORY_RESET, 0U, XIAOTAI_UI_LOCAL_HANGUP);
    assert(!system_ran());
    platform_answers();
    assert(wait_until(system_ran, 1000U) && g_cloud.call_hangup_calls == 1U);
    finish_call_end();

    boot_system_action();
    (void)ring_from("system-ringing");
    end_while_platform_waits(CALL_REJECT, XIAOTAI_UI_FACTORY_RESET, 0U, XIAOTAI_UI_LOCAL_REJECT);
    assert(!system_ran());
    platform_answers();
    assert(wait_until(system_ran, 1000U) && g_cloud.call_reject_calls == 1U);
    finish_call_end();

    boot_system_action();
    g_cloud.auto_rtc_connect = false;
    view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
    assert(call_dialing());
    end_while_platform_waits(CALL_CANCEL, XIAOTAI_UI_FACTORY_RESET, 0U, XIAOTAI_UI_LOCAL_HANGUP);
    assert(!system_ran());
    platform_answers();
    assert(wait_until(system_ran, 1000U) && g_cloud.call_cancel_calls == 1U);
    finish_call_end();
    puts("  [pass] call_end_system_action");
}
