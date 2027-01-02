// SPDX-License-Identifier: MIT
/* Reuse the real owner, lease manager and worker. Only the access result is scripted. */
#define ACCESS_CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

static unsigned access_failures;
static bool slow_access;
static xiaotai_err_t access_result;
static xiaotai_signal_t first_access;

static xiaotai_err_t scripted_access(xiaotai_cloud_service_session *s, xiaotai_cloud_service_access *out)
{
    ACCESS_CHECK(!xiaotai_on_owner());
    if (g_cloud.ai_access_calls >= access_failures) return fc_ai_access(s, out);
    if (++g_cloud.ai_access_calls == 1) xiaotai_signal_give(&first_access);
    if (slow_access) xiaotai_os_host_advance_us(1100000);
    return access_result;
}

static void boot_access(xiaotai_err_t result, unsigned failures)
{
    boot_env(5000, 5000);
    g_media.preferred = XIAOTAI_VIDEO_OFF; /* No standby listener borrowing the link. */
    ACCESS_CHECK(!xiaotai_signal_init(&first_access));
    ACCESS_CHECK(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_BOUND}));
    access_result = result;
    access_failures = failures;
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.ai_access = scripted_access;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)&g_cloud, &ops);
    settle();
}

static void start_access(void)
{
    const xiaotai_ui_request_t start = make_req(XIAOTAI_UI_AI_START, 0);
    ACCESS_CHECK(!xiaotai_ui_post(&start));
    ACCESS_CHECK(xiaotai_signal_take(&first_access, 1000));
}

static void test_ai_access_retry(void)
{
    const struct {
        xiaotai_err_t error;
        unsigned failures, attempts;
        bool slow;
    } cases[] = {
        {XIAOTAI_FAIL, 1, 2, false},
        {XIAOTAI_ERR_TIMEOUT, 1, 2, false},
        {XIAOTAI_FAIL, 5, 2, false},
        {XIAOTAI_ERR_NOT_ALLOWED, 5, 1, false},
        {XIAOTAI_ERR_INVALID_RESPONSE, 5, 1, false},
        {XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND, 5, 1, false},
        {XIAOTAI_ERR_INVALID_ARG, 5, 1, false},
        {XIAOTAI_FAIL, 5, 1, true},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        boot_access(cases[i].error, cases[i].failures);
        slow_access = cases[i].slow;
        const int64_t start = xiaotai_time_us();
        start_access();
        settle();
        slow_access = false;
        const int64_t elapsed = xiaotai_time_us() - start;
        ACCESS_CHECK(g_cloud.ai_access_calls == cases[i].attempts);
        if (cases[i].attempts == 2) ACCESS_CHECK(elapsed >= 200000 && elapsed < 1000000);
        if (cases[i].failures >= cases[i].attempts) {
            const xiaotai_ui_snapshot_t failed = snap_now();
            ACCESS_CHECK(failed.ai.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());
            ACCESS_CHECK(failed.ai_start_error == XIAOTAI_UI_AI_START_ERROR_CONNECT);
            ACCESS_CHECK(failed.ai_start_error_seq == 1 && failed.last_failures == 1);
            access_failures = 0;
            view_post(XIAOTAI_UI_AI_START, 0);
        }
        const xiaotai_ui_snapshot_t active = snap_now();
        ACCESS_CHECK(active.ai.state == XIAOTAI_UI_SESSION_ACTIVE && !active.ai_start_error);
        view_post(XIAOTAI_UI_AI_STOP, active.ai.generation);
        ACCESS_CHECK(xiaotai_lease_idle());
        xiaotai_signal_deinit(&first_access);
    }
}

static void test_ai_access_cancel(void)
{
    enum { STOP, ANSWER, RESET, UNBIND, OFFLINE, RECONNECT };
    for (unsigned scene = STOP; scene <= RECONNECT; ++scene) {
        boot_access(XIAOTAI_FAIL, 1);
        start_access();
        /* Prove the worker is still waiting, then fence the owner during backoff. */
        ACCESS_CHECK(xiaotai_live_wait_workers_idle(25) == XIAOTAI_ERR_BUSY);
        const int64_t start = xiaotai_time_us();
        ACCESS_CHECK(!xiaotai_run(on_settled, NULL) && xiaotai_signal_take(&s_settled, 100));
        const xiaotai_ui_snapshot_t pending = snap_now();
        ACCESS_CHECK(pending.ai.state == XIAOTAI_UI_SESSION_CONNECTING);
        if (scene == STOP) post_owner(XIAOTAI_UI_AI_STOP, pending.ai.generation);
        if (scene == ANSWER) {
            const uint64_t gen = ring_from("preempt");
            ACCESS_CHECK(snap_now().ai.state == XIAOTAI_UI_SESSION_CONNECTING);
            post_owner(XIAOTAI_UI_ANSWER, gen);
        }
        if (scene == RESET) xiaotai_live_reset();
        if (scene == UNBIND) ACCESS_CHECK(!xiaotai_run(remote_unbind_owner, NULL));
        if (scene == OFFLINE) ACCESS_CHECK(!xiaotai_live_set_online(false, 0));
        if (scene == RECONNECT) ACCESS_CHECK(!xiaotai_live_set_online(true, 2));
        settle();
        const int64_t elapsed = xiaotai_time_us() - start;
        printf("access cancel scene=%u elapsed_us=%lld\n", scene, (long long)elapsed);
        ACCESS_CHECK(elapsed < 125000 && g_cloud.ai_access_calls == 1);
        if (scene != RESET) {
            const xiaotai_ui_snapshot_t after = snap_now();
            ACCESS_CHECK(after.ai.state == XIAOTAI_UI_SESSION_IDLE);
            if (scene == OFFLINE) ACCESS_CHECK(after.ai_start_error == XIAOTAI_UI_AI_START_ERROR_OFFLINE);
            if (scene == ANSWER) {
                ACCESS_CHECK(after.call.state == XIAOTAI_UI_CALL_TALKING);
                view_post(XIAOTAI_UI_HANGUP, after.call.generation);
            }
        }
        ACCESS_CHECK(xiaotai_lease_idle());
        xiaotai_signal_deinit(&first_access);
    }
}

#undef ACCESS_CHECK
