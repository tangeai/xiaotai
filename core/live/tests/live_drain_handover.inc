// SPDX-License-Identifier: MIT
/* Regressions for core/live RTC drain handover, concurrent reset,
 * drain-vs-connect race, BUSY probe on RTC_CLOSED, and worker owner-post retry. */
#undef NDEBUG
#include <assert.h>

static xiaotai_signal_t g_dh_idle_entered;
static xiaotai_signal_t g_dh_idle_resume;
static atomic_uint g_dh_idle_calls;
static atomic_ullong g_dh_last_idle_gen;
static atomic_bool g_dh_reset_done;

static xiaotai_err_t dh_handoff_reset_rtc_start(xiaotai_cloud_service_session *s,
                                                xiaotai_cloud_service_rtc_mode mode,
                                                uint64_t generation)
{
    if (mode == XIAOTAI_CLOUD_SERVICE_RTC_IDLE) {
        const unsigned n = atomic_fetch_add(&g_dh_idle_calls, 1U) + 1U;
        atomic_store(&g_dh_last_idle_gen, generation);
        if (n == 1U) {
            xiaotai_signal_give(&g_dh_idle_entered);
            assert(xiaotai_signal_take(&g_dh_idle_resume, 3000U));
            return XIAOTAI_ERR_BUSY;
        }
        return XIAOTAI_OK;
    }
    return fc_rtc_start(s, mode, generation);
}

static void dh_reset_thread(void *arg)
{
    (void)arg;
    xiaotai_live_reset();
    atomic_store(&g_dh_reset_done, true);
    xiaotai_task_exit();
}

typedef struct {
    uint64_t call_gen;
    uint64_t drain_gen;
    xiaotai_signal_t done;
} dh_connect_race_t;

static void dh_connect_race_owner(void *ctx)
{
    dh_connect_race_t *arg = (dh_connect_race_t *)ctx;
    live_lock_acquire();
    g_live.call.handover_gen = 0U;
    g_live.draining_rtc_gen = arg->drain_gen;
    live_lock_release();
    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    live_call_connect_owner(arg->call_gen);
    xiaotai_signal_give(&arg->done);
}

/* 1. [P1] RTC_CLOSED for a previously failed draining RTC (ev->result != OK)
 * must use the drain probe result (OK / INVALID_STATE -> OK) rather than
 * aborting a waiting incoming answer with XIAOTAI_UI_HANDOVER_FAILED. */
static void test_dh_1_closed_error_result_does_not_fail_handover(void)
{
    static const struct {
        xiaotai_err_t ev_result;
        xiaotai_err_t probe_err;
        bool expect_talk;
    } cases[] = {
        {XIAOTAI_FAIL, XIAOTAI_OK, true},
        {XIAOTAI_ERR_TIMEOUT, XIAOTAI_ERR_INVALID_STATE, true},
        {XIAOTAI_OK, XIAOTAI_FAIL, false},
    };
    for (unsigned i = 0U; i < sizeof cases / sizeof cases[0]; ++i) {
        boot_env(1500U, 1500U);
        install_extensions(&g_cloud);
        g_cloud.auto_rtc_connect = true;

        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0U, 81U + i);
        const uint64_t call_gen = snap_now().call.generation;
        assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);

        xiaotai_live_set_handover_defer(true);
        view_post(XIAOTAI_UI_ANSWER, call_gen);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);

        const uint64_t stale_rtc = 500U + i;
        live_lock_acquire();
        assert(g_live.call.lease.active && g_live.call.lease.granted);
        g_live.call.handover_defer = false;
        g_live.draining_rtc_gen = stale_rtc;
        live_lock_release();

        g_cloud.rtc_idle_err = cases[i].probe_err;
        const xiaotai_cloud_service_rtc_event closed = {
            .generation = stale_rtc,
            .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
            .result = cases[i].ev_result,
        };
        assert(xiaotai_live_feed_rtc_event(&closed) == XIAOTAI_OK);
        settle();

        if (cases[i].expect_talk) {
            assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);
            feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
            assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
            g_cloud.rtc_idle_err = XIAOTAI_OK;
            view_post(XIAOTAI_UI_HANGUP, call_gen);
        } else {
            const xiaotai_ui_snapshot_t s = snap_now();
            assert(s.call.state == XIAOTAI_UI_CALL_IDLE);
            assert(s.call.end_reason == XIAOTAI_UI_HANDOVER_FAILED);
        }
        assert(xiaotai_lease_idle());
    }
    puts("  [pass] dh_1_closed_error_result_does_not_fail_handover");
}

/* 2. [P1] AI handoff flush hitting BUSY on RTC_IDLE while xiaotai_live_reset()
 * concurrently sets io_stopping MUST still record draining_rtc_gen so reset
 * drains the old RTC to IDLE before wiping global state. */
static void test_dh_2_ai_handoff_busy_drain_reset_race(void)
{
    assert(xiaotai_signal_init(&g_dh_idle_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_dh_idle_resume) == XIAOTAI_OK);
    atomic_store(&g_dh_idle_calls, 0U);
    atomic_store(&g_dh_last_idle_gen, 0U);
    atomic_store(&g_dh_reset_done, false);

    ai313_setup(false);
    const uint64_t ai_rtc = ai313_start_active_ai();

    live_lock_acquire();
    g_live.cloud_ops.rtc_start = dh_handoff_reset_rtc_start;
    live_lock_release();

    feed_ai(ai_rtc,
            "{\"jsonrpc\":\"2.0\",\"id\":\"dh2-rst\",\"method\":\"device_action\","
            "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\",\"call_type\":\"audio\"}}}");
    assert(xiaotai_signal_take(&g_dh_idle_entered, 2000U));

    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "dh2_reset",
        .entry = dh_reset_thread,
        .arg = NULL,
        .stack_bytes = 8192U,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&cfg, &task) == XIAOTAI_OK);

    const int64_t stop_dl = xiaotai_time_us() + 2000000LL;
    bool stopping = false;
    while (!stopping && xiaotai_time_us() < stop_dl) {
        live_lock_acquire();
        stopping = g_live.ai.io_stopping;
        live_lock_release();
        if (!stopping) xiaotai_delay_ms(1U);
    }
    assert(stopping);

    xiaotai_signal_give(&g_dh_idle_resume);
    const int64_t done_dl = xiaotai_time_us() + 3000000LL;
    while (!atomic_load(&g_dh_reset_done) && xiaotai_time_us() < done_dl) xiaotai_delay_ms(2U);
    assert(atomic_load(&g_dh_reset_done));

    assert(atomic_load(&g_dh_idle_calls) >= 2U);
    assert(atomic_load(&g_dh_last_idle_gen) == ai_rtc);
    assert(xiaotai_lease_idle());

    xiaotai_signal_deinit(&g_dh_idle_entered);
    xiaotai_signal_deinit(&g_dh_idle_resume);
    puts("  [pass] dh_2_ai_handoff_busy_drain_reset_race");
}

/* 3. [P1] live_call_connect_owner() observing a concurrently set draining_rtc_gen
 * after handover_gen was cleared MUST arm access_retry_gen and the drain retry
 * timer so the call advances once the drain completes instead of wedging. */
static void test_dh_3_call_connect_concurrent_draining_rtc_arms_retry(void)
{
    boot_env(1500U, 1500U);
    install_extensions(&g_cloud);
    g_cloud.auto_rtc_connect = true;

    wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0U, 85U);
    const uint64_t call_gen = snap_now().call.generation;
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);

    xiaotai_live_set_handover_defer(true);
    view_post(XIAOTAI_UI_ANSWER, call_gen);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);

    dh_connect_race_t arg = {.call_gen = call_gen, .drain_gen = 777U};
    assert(xiaotai_signal_init(&arg.done) == XIAOTAI_OK);
    assert(xiaotai_run(dh_connect_race_owner, &arg) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&arg.done, 2000U));
    xiaotai_signal_deinit(&arg.done);

    live_lock_acquire();
    const uint64_t retry_gen = g_live.call.access_retry_gen;
    const uint32_t timer_id = g_live.drain_timer_id;
    live_lock_release();
    assert(retry_gen == call_gen && timer_id != 0U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);

    /* Release BUSY without sending RTC_CLOSED: drain retry timer alone must wake call. */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const xiaotai_ui_snapshot_t conn = wait_for_call_state(call_gen, XIAOTAI_UI_CALL_CONNECTING, 1000U);
    assert(conn.call.state == XIAOTAI_UI_CALL_CONNECTING);
    feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");
    assert(snap_now().call.state == XIAOTAI_UI_CALL_TALKING);
    view_post(XIAOTAI_UI_HANGUP, call_gen);
    assert(xiaotai_lease_idle());
    puts("  [pass] dh_3_call_connect_concurrent_draining_rtc_arms_retry");
}

/* 4. [P2] RTC_CLOSED on the non-view/non-ai-handoff drain branch MUST probe
 * live_sess_stop_cloud_rtc() first and retain draining_rtc_gen + fg_lease when
 * the backend slot is still transiently BUSY. */
static void test_dh_4_drain_closed_else_branch_probes_busy(void)
{
    boot_env(1500U, 1500U);
    g_cloud.auto_ai_handshake = true;
    g_cloud.auto_rtc_connect = true;

    view_post(XIAOTAI_UI_AI_START, 0U);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    const uint64_t ai_rtc = g_cloud.last_rtc_gen;

    const xiaotai_cloud_service_call_signal sig = {
        .online_generation = 1U,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "dh4-room",
        .caller_id = "dh4-peer",
    };
    assert(xiaotai_live_feed_call_signal(&sig) == XIAOTAI_OK);
    settle();
    const uint64_t call_gen = snap_now().call.generation;
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);

    g_cloud.rtc_idle_err = XIAOTAI_ERR_BUSY;
    const unsigned starts_before = g_cloud.rtc_start_calls;
    view_post(XIAOTAI_UI_ANSWER, call_gen);
    assert(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);

    /* Deliver RTC_CLOSED while backend IDLE probe STILL returns BUSY. */
    const unsigned idles_before = g_cloud.rtc_idle_calls;
    const xiaotai_cloud_service_rtc_event closed = {
        .generation = ai_rtc,
        .state = XIAOTAI_CLOUD_SERVICE_RTC_CLOSED,
        .result = XIAOTAI_OK,
    };
    assert(xiaotai_live_feed_rtc_event(&closed) == XIAOTAI_OK);
    settle();

    live_lock_acquire();
    const uint64_t draining_after = g_live.draining_rtc_gen;
    const bool fg_active = g_live.fg_lease.active;
    const uint32_t timer_id = g_live.drain_timer_id;
    live_lock_release();
    assert(g_cloud.rtc_idle_calls > idles_before);
    assert(draining_after == ai_rtc && fg_active && timer_id != 0U);
    assert(snap_now().call.state == XIAOTAI_UI_CALL_ANSWERING);
    assert(g_cloud.rtc_start_calls == starts_before);

    /* Release BUSY: drain retry timer must finish draining and reach TALKING. */
    g_cloud.rtc_idle_err = XIAOTAI_OK;
    const xiaotai_ui_snapshot_t talk = wait_for_call_state(call_gen, XIAOTAI_UI_CALL_TALKING, 1000U);
    assert(talk.call.state == XIAOTAI_UI_CALL_TALKING);
    view_post(XIAOTAI_UI_HANGUP, call_gen);
    assert(xiaotai_lease_idle());
    puts("  [pass] dh_4_drain_closed_else_branch_probes_busy");
}

/* 5. [P2] live_sess_call_exec_io_op() MUST retry transient XIAOTAI_ERR_NO_MEM
 * from xiaotai_run() for both call_subscribed and call_wire_failed instead of
 * stranding the call in CALL_SUB_PENDING until timeout. */
static void test_dh_5_call_subscribe_owner_queue_full_retries(void)
{
    s_test_main_tid = pthread_self();
    for (unsigned fail = 0U; fail < 2U; ++fail) {
        boot_env(2000U, 2000U);
        install_extensions(&g_cloud);
        g_cloud.auto_rtc_connect = true;

        wx_event(XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING, 0U, 88U + fail);
        const uint64_t call_gen = snap_now().call.generation;
        view_post(XIAOTAI_UI_ANSWER, call_gen);
        assert(snap_now().call.state == XIAOTAI_UI_CALL_CONNECTING);

        g_cloud.rtc_sub_audio_err = fail ? XIAOTAI_FAIL : XIAOTAI_OK;
        atomic_store(&s_worker_nomem_posts, 3U);
        feed_signal(g_cloud.last_rtc_gen, XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, 0, XIAOTAI_OK, "");

        const xiaotai_ui_snapshot_t s =
            wait_for_call_state(call_gen, fail ? XIAOTAI_UI_CALL_IDLE : XIAOTAI_UI_CALL_TALKING, 1000U);
        assert(atomic_load(&s_worker_nomem_posts) == 0U);
        if (fail) {
            assert(s.call.state == XIAOTAI_UI_CALL_IDLE && s.call.end_reason == XIAOTAI_UI_CLOUD_FAILED);
        } else {
            assert(s.call.state == XIAOTAI_UI_CALL_TALKING && s.call.media_ready == 1U);
            view_post(XIAOTAI_UI_HANGUP, call_gen);
        }
        assert(xiaotai_lease_idle());
    }
    atomic_store(&s_worker_nomem_posts, 0U);
    puts("  [pass] dh_5_call_subscribe_owner_queue_full_retries");
}

/* 6. [P2] live_sess_room_exec_io_op() MUST retry transient XIAOTAI_ERR_NO_MEM
 * from xiaotai_run(room_wire_failed) so a failed SET_MIC never permanently
 * wedges ROOM_MIC_PENDING on an active room. */
static void test_dh_6_room_mic_fail_owner_queue_full_retries(void)
{
    s_test_main_tid = pthread_self();
    boot_env(2000U, 2000U);
    g_cloud.auto_rtc_connect = true;

    view_post(XIAOTAI_UI_ROOM_JOIN, 0U);
    join_ack();
    assert(snap_now().room.state == XIAOTAI_UI_SESSION_ACTIVE);

    g_cloud.rtc_cmd_err = XIAOTAI_FAIL;
    atomic_store(&s_worker_nomem_posts, 3U);
    view_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);

    const int64_t dl = xiaotai_time_us() + 1000000LL;
    while (snap_now().room.state != XIAOTAI_UI_SESSION_IDLE && xiaotai_time_us() < dl) {
        xiaotai_delay_ms(5U);
    }
    settle();
    const xiaotai_ui_snapshot_t s = snap_now();
    live_lock_acquire();
    const uint8_t mic_bits = g_live.room.mic;
    live_lock_release();
    assert(atomic_load(&s_worker_nomem_posts) == 0U);
    assert(s.room.state == XIAOTAI_UI_SESSION_IDLE && s.ptt == 0U && mic_bits == 0U);
    assert(xiaotai_lease_idle());
    atomic_store(&s_worker_nomem_posts, 0U);
    puts("  [pass] dh_6_room_mic_fail_owner_queue_full_retries");
}

static void test_live_drain_handover_all(void)
{
    test_dh_1_closed_error_result_does_not_fail_handover();
    test_dh_2_ai_handoff_busy_drain_reset_race();
    test_dh_3_call_connect_concurrent_draining_rtc_arms_retry();
    test_dh_4_drain_closed_else_branch_probes_busy();
    test_dh_5_call_subscribe_owner_queue_full_retries();
    test_dh_6_room_mic_fail_owner_queue_full_retries();
}
