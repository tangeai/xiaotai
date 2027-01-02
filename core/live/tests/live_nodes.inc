// SPDX-License-Identifier: MIT
/* Replay the public actions against the same owner and media doubles as the
 * business suite. Keep all observations active in optimized builds. */
#define NODE_CHECK(expr) do { if (!(expr)) { fprintf(stdout, "failed: %s\n", #expr); fflush(stdout); abort(); } } while (0)

static void send_counts(uint64_t rtc, unsigned up, unsigned down)
{
    xiaotai_args_t args = {0};
    snprintf(args.text, sizeof args.text, "%llu %u %u", (unsigned long long)rtc, up, down);
    NODE_CHECK(!xiaotai_event_emit("cloud.service.room_audio", &args, NULL, 0));
    settle();
}

static void check_counts(unsigned up, unsigned down)
{
    const xiaotai_ui_snapshot_t snap = snap_now();
    NODE_CHECK(snap.room_up == up && snap.room_down == down);
}

static long long node_time(const char *line, const char *key)
{
    const char *value = strstr(line, key);
    NODE_CHECK(value);
    value += strlen(key);
    char *end;
    const long long n = strtoll(value, &end, 10);
    NODE_CHECK(end != value && n >= 0);
    return n;
}

static void test_live_nodes(void)
{
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    NODE_CHECK(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
    boot_env(500, 500);
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    const uint64_t room = snap_now().room.generation, rtc = g_cloud.last_rtc_gen;
    check_counts(0, 0);
    for (unsigned i = 0; i < 2; ++i) {
        view_post(XIAOTAI_UI_ROOM_TALK, room);
        NODE_CHECK(snap_now().ptt);
        feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT, 2 + 2 * i, XIAOTAI_OK, NULL);
        view_post(XIAOTAI_UI_ROOM_LISTEN, room);
        NODE_CHECK(!snap_now().ptt);
        feed_signal(rtc, XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT, 3 + 2 * i, XIAOTAI_OK, NULL);
    }
    NODE_CHECK(!xiaotai_live_set_room_metrics(room, 3, "peer", 0, 0, 72));
    send_counts(rtc, 1, 0);
    check_counts(1, 0);
    send_counts(rtc, 2, 3);
    check_counts(2, 3);
    const xiaotai_ui_snapshot_t updated = snap_now();
    NODE_CHECK(updated.room_members == 3 && !strcmp(updated.talker, "peer") && updated.room_signal == 72);
    view_post(XIAOTAI_UI_ROOM_LEAVE, room);
    check_counts(0, 0);
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    send_counts(rtc, 99, 99);
    check_counts(0, 0);
    send_counts(g_cloud.last_rtc_gen, 4, 7);
    check_counts(4, 7);

    boot_env(500, 500);
    check_counts(0, 0);
    /* The failed gate must not add a third press/open pair to the log. */
    view_post(XIAOTAI_UI_ROOM_JOIN, 0);
    join_ack();
    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.set_capture = v3_set_capture;
    xiaotai_live_set_media(&media);
    const unsigned before = s_v3_set_capture_calls;
    s_v3_capture_error = true;
    view_post(XIAOTAI_UI_ROOM_TALK, snap_now().room.generation);
    s_v3_capture_error = false;
    NODE_CHECK(s_v3_set_capture_calls > before && !snap_now().ptt);

    boot_env(500, 500);
    view_post(XIAOTAI_UI_AI_START, 0);
    NODE_CHECK(snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    send_counts(g_cloud.last_rtc_gen, 88, 88);
    check_counts(0, 0);
    view_post(XIAOTAI_UI_AI_INTERRUPT, snap_now().ai.generation);
    feed_ai(g_cloud.last_rtc_gen, "{\"method\":\"round_start\"}");
    feed_ai(g_cloud.last_rtc_gen, "{\"method\":\"interrupt\"}");
    settle();
    const xiaotai_cloud_service_call_signal call = {
        .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "incoming", .caller_id = "peer"};
    NODE_CHECK(!xiaotai_live_feed_call_signal(&call));
    settle();
    view_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    NODE_CHECK(snap_now().ai.state == XIAOTAI_UI_SESSION_IDLE);
    send_counts(g_cloud.last_rtc_gen, 77, 77);
    check_counts(0, 0);

    boot_env(500, 500);
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    NODE_CHECK(snap_now().view.state == XIAOTAI_UI_SESSION_ACTIVE);
    view_post(XIAOTAI_UI_VIEW_CLOSE, snap_now().view.generation);
    NODE_CHECK(xiaotai_lease_idle());
    g_cloud.rtc_sub_audio_err = XIAOTAI_FAIL;
    view_post(XIAOTAI_UI_VIEW_OPEN, 0);
    NODE_CHECK(snap_now().view.state == XIAOTAI_UI_SESSION_IDLE && xiaotai_lease_idle());

    fflush(stderr);
    NODE_CHECK(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    rewind(log);
    const char *const names[] = {"t_ptt_press=", "t_gate_open=", "t_ptt_release=", "t_listen_confirm=",
        "t_accepted=", "source=button ", "source=barge_in ", "source=preempt ",
        "op=subscribe stream=14 ", "op=unsubscribe stream=14 ", "view release "};
    const unsigned expected[] = {2, 2, 2, 2, 1, 1, 1, 1, 2, 1, 2};
    unsigned seen[sizeof expected / sizeof *expected] = {0};
    char line[512];
    while (fgets(line, sizeof line, log)) {
        fputs(line, stderr);
        for (size_t i = 0; i < sizeof seen / sizeof *seen; ++i) {
            const char *node = strstr(line, names[i]);
            if (!node) continue;
            ++seen[i];
            const char *start = i < 2 ? "t_ptt_press=" : i < 4 ? "t_ptt_release=" :
                                i == 10 ? "t_release=" : i >= 5 && i <= 7 ? "t_interrupt=" : "t_start=";
            const char *done = i < 2 ? "t_gate_open=" : i < 4 ? "t_listen_confirm=" :
                               i == 4 ? "t_accepted=" : "t_done=";
            const long long t = node_time(line, start);
            NODE_CHECK(t > 0 && node_time(line, done) - t == node_time(line, "elapsed_us="));
            if (i == 8) NODE_CHECK(strstr(line, seen[i] == 1 ? "err=0 " : "err=-1 "));
            if (i == 9) NODE_CHECK(strstr(line, "err=0 "));
        }
    }
    fclose(log);
    for (size_t i = 0; i < sizeof seen / sizeof *seen; ++i) {
        if (seen[i] != expected[i]) fprintf(stderr, "%s count=%u\n", names[i], seen[i]);
    }
    NODE_CHECK(!memcmp(seen, expected, sizeof seen));
}
#undef NODE_CHECK
