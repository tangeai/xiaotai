// SPDX-License-Identifier: MIT
/* Exercise the public signal and action paths with the real notice workers. */
#define END_CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

static void check_device_end(unsigned cancel, unsigned reject, unsigned hangup)
{
    END_CHECK(g_cloud.call_cancel_calls == cancel);
    END_CHECK(g_cloud.call_reject_calls == reject);
    END_CHECK(g_cloud.call_hangup_calls == hangup);
}

static void test_device_end_rollback(void)
{
    for (unsigned pump = 0; pump < 2; ++pump) {
        boot_call_end(5000);
        test_caps = (xiaotai_media_video_capabilities_t){
            .up_mask = 1U << XIAOTAI_VIDEO_H264, .down_mask = 1U << XIAOTAI_VIDEO_MJPEG,
            .duplex_mask = 2, .screen_width = 320, .screen_height = 240};
        install_extensions(&g_cloud);
        view_post(XIAOTAI_UI_VIDEO_DIAL, snap_now().contacts_generation);
        END_CHECK(call_dialing() && snap_now().call.video);
        const xiaotai_cloud_service_call_signal answer = device_video_answer();
        END_CHECK(!xiaotai_live_feed_call_signal(&answer));
        if (pump) g_asm.pump_start_err = XIAOTAI_FAIL;
        else g_media.start_status = XIAOTAI_MEDIA_IO;
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
        END_CHECK(call_idle() && snap_now().call.end_reason == XIAOTAI_UI_MEDIA_FAILED);
        END_CHECK(g_cloud.rtc_sub_audio_calls == 1 && g_media.start_calls == 1 && g_asm.pump_starts == pump);
        check_device_end(0, 0, 1);
        END_CHECK(!strcmp(g_cloud.last_hangup_room, "out-room-1"));
        finish_call_end();
    }
}

static void test_remote_call_end(void)
{
    enum { PEER, STALE, LOCAL, FAILED, LOCAL_AFTER_PEER, CONCURRENT, DELETED };
    for (unsigned scene = PEER; scene <= DELETED; ++scene) {
        boot_call_end(5000);
        const uint64_t gen = talk_with("peer-end");
        const xiaotai_cloud_service_rtc_event ended = {
            .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED,
            .result = scene == FAILED ? XIAOTAI_FAIL : XIAOTAI_OK};
        if (scene == CONCURRENT)
            end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, gen, XIAOTAI_UI_LOCAL_HANGUP);
        if (scene == DELETED || scene == CONCURRENT) {
            const xiaotai_cloud_service_call_signal sig = {
                .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL, .room_id = "peer-end"};
            END_CHECK(!xiaotai_live_feed_call_signal(&sig));
        } else {
            xiaotai_cloud_service_rtc_ended_event detail = {
                .event = ended, .reason = scene == LOCAL ? XIAOTAI_CLOUD_SERVICE_RTC_END_LOCAL
                                                         : XIAOTAI_CLOUD_SERVICE_RTC_END_REMOTE};
            if (scene == FAILED) detail.reason = XIAOTAI_CLOUD_SERVICE_RTC_END_FAILED;
            if (scene == STALE) ++detail.event.generation;
            END_CHECK(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL, NULL, &detail, sizeof detail));
            settle();
            END_CHECK(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
            if (scene == LOCAL_AFTER_PEER) view_post(XIAOTAI_UI_HANGUP, gen);
        }
        END_CHECK(!xiaotai_live_feed_rtc_event(&ended));
        END_CHECK(!xiaotai_live_feed_rtc_event(&ended));
        if (scene == CONCURRENT) platform_answers();
        settle();
        END_CHECK(call_idle() && xiaotai_lease_idle());
        check_device_end(0, 0, scene == LOCAL || scene == FAILED || scene == STALE || scene == CONCURRENT);
        finish_call_end();
    }
}

static void test_device_end_disconnect(void)
{
    for (unsigned failed = 0; failed < 2; ++failed) {
        boot_call_end(5000);
        (void)talk_with("disconnect");
        const xiaotai_cloud_service_rtc_event event = {
            .generation = g_cloud.last_rtc_gen,
            .state = failed ? XIAOTAI_CLOUD_SERVICE_RTC_CLOSED : XIAOTAI_CLOUD_SERVICE_RTC_ENDED,
            .result = failed ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK};
        END_CHECK(!xiaotai_live_feed_rtc_event(&event));
        END_CHECK(!xiaotai_live_feed_rtc_event(&event));
        settle();
        END_CHECK(call_idle());
        END_CHECK(snap_now().call.end_reason == (failed ? XIAOTAI_UI_CLOUD_FAILED : XIAOTAI_UI_PEER_HANGUP));
        check_device_end(0, 0, 1);
        END_CHECK(!strcmp(g_cloud.last_hangup_room, "disconnect"));
        finish_call_end();
    }
}

static void test_device_end_dial(void)
{
    for (unsigned answer = 0; answer < 3; ++answer) {
        boot_call_end(5000);
        g_cloud.auto_rtc_connect = false;
        view_post(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        if (answer == 1) {
            const xiaotai_cloud_service_call_signal signal = {
                .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED, .room_id = "out-room-1"};
            END_CHECK(!xiaotai_live_feed_call_signal(&signal));
            settle();
        } else if (answer == 2) {
            feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "out-room-1");
        }
        END_CHECK(call_dialing());
        view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
        check_device_end(!answer, 0, answer != 0);
        finish_call_end();
    }
}

static void test_device_end_answer(void)
{
    for (unsigned step = 0; step < 3; ++step) {
        boot_call_end(5000);
        if (!step) {
            live_lock_acquire();
            g_live.config.ring_timeout_ms = 100;
            live_lock_release();
        } else if (step == 1) g_cloud.call_info_err = XIAOTAI_FAIL;
        else g_cloud.rtc_start_err = XIAOTAI_FAIL;
        const uint64_t gen = ring_from("incoming");
        if (step) view_post(XIAOTAI_UI_ANSWER, gen);
        END_CHECK(wait_until(call_idle, 1000));
        settle();
        END_CHECK(snap_now().call.end_reason == (step ? XIAOTAI_UI_CLOUD_FAILED : XIAOTAI_UI_RING_TIMEOUT));
        check_device_end(0, !step, step != 0);
        finish_call_end();
    }
}

static void test_device_end_reset(void)
{
    for (unsigned step = 0; step < 3; ++step) {
        boot_call_end(5000);
        const uint64_t gen = talk_with("sealed");
        END_CHECK(!xiaotai_live_set_online(false, 0));
        g_cloud.hangup_busy = 2;
        if (step) {
            s_fail_notice_create = true;
            post_owner(XIAOTAI_UI_HANGUP, gen);
            check_device_end(0, 0, 0);
            if (step == 2) {
                xiaotai_cloud_service_session *original = g_live.cloud_session;
                xiaotai_live_set_cloud(NULL, NULL);
                xiaotai_live_set_cloud(original, &k_fake_cloud_ops);
            }
            s_fail_notice_create = false;
        }
        const int64_t before = xiaotai_time_us();
        xiaotai_live_reset();
        END_CHECK(xiaotai_time_us() - before < 2000000);
        END_CHECK(!xiaotai_live_wait_workers_idle(0));
        check_device_end(0, 0, step != 2);
        END_CHECK(g_cloud.hangup_busy == (step == 2 ? 2U : 0U));
        finish_call_end();
    }
}

static void test_device_end_delivery(void)
{
    boot_call_end(5000);
    const uint64_t gen = talk_with("retry");
    s_fail_notice_create = true;
    post_owner(XIAOTAI_UI_HANGUP, gen);
    /* Replay the same room while the first END is still awaiting its worker. */
    post_owner(XIAOTAI_UI_REJECT, ring_from("retry"));
    live_lock_acquire();
    END_CHECK(g_live.call.notice_count == 1);
    live_lock_release();
    s_fail_notice_create = false;
    END_CHECK(wait_until(hung_up, 1000));
    settle();
    check_device_end(0, 0, 1);
    finish_call_end();

    /* Rebinding invalidates the attempt even if the handle and presence stay the same. */
    boot_call_end(5000);
    xiaotai_ui_binding_t binding = {.state = XIAOTAI_UI_BOUND, .generation = 10};
    END_CHECK(!xiaotai_live_set_binding(&binding));
    const uint64_t old = talk_with("old-login");
    g_cloud.hangup_error = XIAOTAI_ERR_TIMEOUT;
    g_cloud.hangup_failures = 1;
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, old, XIAOTAI_UI_LOCAL_HANGUP);
    ++binding.generation;
    END_CHECK(!xiaotai_live_set_binding(&binding));
    platform_answers();
    settle();
    check_device_end(0, 0, 0);
    finish_call_end();

    for (unsigned i = 0; i < 3; ++i) {
        boot_call_end(5000);
        const uint64_t call = talk_with("budget");
        g_cloud.hangup_error = i ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_ERR_INVALID_ARG;
        g_cloud.hangup_failures = i == 1 ? 1 : 10;
        view_post(XIAOTAI_UI_HANGUP, call);
        check_device_end(0, 0, i == 1);
        END_CHECK(g_cloud.hangup_failures == (i == 0 ? 9U : i == 1 ? 0U : 7U));
        finish_call_end();
    }
}

/* Hold the owner fence past its deadline while an admitted END still
 * borrows the session. Reset cannot return until that HTTP call exits. */
static void test_notice_reset_timeout(void)
{
    boot_call_end(5000);
    const uint64_t gen = talk_with("reset-timeout");
    end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, gen, XIAOTAI_UI_LOCAL_HANGUP);
    END_CHECK(live_sess_enter_operation());
    atomic_store(&g_p0_3_reset_done, false);
    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "notice_reset", .entry = p0_3_reset_thread, .stack_bytes = 8192U,
        .stack = XIAOTAI_MEM_INTERNAL, .priority = 4U, .core = XIAOTAI_CORE_ANY,
    };
    END_CHECK(!xiaotai_task_create(&cfg, &task));
    bool closed = false;
    for (unsigned i = 0; i < 100 && !closed; ++i) {
        xiaotai_os_host_advance_us(21000000LL);
        live_sess_notify_progress();
        xiaotai_delay_ms(3);
        live_lock_acquire();
        closed = live_sess_deadline_expired(g_live_variant.notice_stop_us);
        live_lock_release();
    }
    END_CHECK(closed && !atomic_load(&g_p0_3_reset_done));
    platform_answers();
    for (unsigned i = 0; i < 200 && !atomic_load(&g_p0_3_reset_done); ++i) xiaotai_delay_ms(3);
    END_CHECK(atomic_load(&g_p0_3_reset_done));
    live_sess_leave_operation();
    check_device_end(0, 0, 1);
    finish_call_end();
}

static void test_device_end_reconnect(const char *scenario)
{
    const bool reject = !strcmp(scenario, "reject");
    const bool retry = !strcmp(scenario, "retry");
    const bool rebind = !strcmp(scenario, "rebind");
    const bool device = !strcmp(scenario, "device");
    const bool dial = rebind || !strcmp(scenario, "dial");
    boot_call_end(5000);
    xiaotai_ui_binding_t binding = {.state = XIAOTAI_UI_BOUND, .generation = 12};
    END_CHECK(!xiaotai_live_set_binding(&binding));
    END_CHECK(!xiaotai_live_set_device_id("first"));
    uint64_t gen = 0;
    if (dial) {
        pause_at = CALL_REQUEST;
        post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        END_CHECK(xiaotai_signal_take(&view_entered, 1000));
    } else {
        gen = reject ? ring_from("reconnect") : talk_with("reconnect");
        if (retry) {
            g_cloud.hangup_error = XIAOTAI_ERR_TIMEOUT;
            g_cloud.hangup_failures = 1;
            end_while_platform_waits(CALL_HANGUP, XIAOTAI_UI_HANGUP, gen, XIAOTAI_UI_LOCAL_HANGUP);
        }
    }
    for (uint64_t online = 2; online <= 3; ++online) {
        END_CHECK(!xiaotai_live_set_online(false, 0));
        if (rebind) ++binding.generation;
        END_CHECK(!xiaotai_live_set_device_id(device ? "second" : "first"));
        END_CHECK(!xiaotai_live_set_binding(&binding));
        END_CHECK(!xiaotai_live_set_online(true, device || rebind ? 1 : online));
    }
    if (dial || retry) {
        platform_answers();
    } else if (!strcmp(scenario, "rtc")) {
        const xiaotai_cloud_service_rtc_event event = {
            .generation = g_cloud.last_rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED, .result = XIAOTAI_OK};
        END_CHECK(!xiaotai_live_feed_rtc_event(&event));
    } else {
        END_CHECK(reject || device || !strcmp(scenario, "talk"));
        view_post(reject ? XIAOTAI_UI_REJECT : XIAOTAI_UI_HANGUP, gen);
    }
    settle();
    END_CHECK(call_idle() && !g_cloud.hangup_failures);
    check_device_end(dial && !rebind, reject, !dial && !reject && !device);
    finish_call_end();
}

#undef END_CHECK
