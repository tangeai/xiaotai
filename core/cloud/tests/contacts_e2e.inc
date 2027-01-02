// SPDX-License-Identifier: MIT
/* Host peers supply wire data. The real MQTT, owner queue, online worker
 * and live business provider share one session throughout each replay. */
#include "xiaotai/cloud_ai_wire.h"

#define BOOK_JSON(rows) "{\"code\":200,\"data\":{\"contacts\":[" rows "]}}"
#define PEER(id, name) "{\"type\":\"device\",\"device_id\":\"" id "\",\"remark\":\"" name "\"}"
#define CHAT(id, name) "{\"type\":\"voip\",\"device_id\":\"" id "\",\"remark\":\"" name "\"}"
#define DEVICE_HINT(action) "{\"type\":\"callers_update\",\"payload\":{\"action\":\"" action \
    "\",\"contact_type\":\"device\",\"peer_id\":\"desk\",\"remark\":\"hint\"}}"

static const char brief[] = "{\"type\":\"callers_update\",\"channel\":\"wx\",\"payload\":{}}";
static const char original[] = BOOK_JSON(PEER("desk", "Kitchen") "," CHAT("friend", "Alice"));
static const char moved[] = BOOK_JSON(PEER("other", "Hall") "," CHAT("other", "Carol") ","
                                      PEER("desk", "Studio") "," CHAT("friend", "Bob"));

xiaotai_err_t __real_xiaotai_event_emit(const char *, const xiaotai_args_t *, const void *, size_t);
xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    const xiaotai_err_t err = __real_xiaotai_event_emit(name, args, data, size);
    if (!err && name && !strcmp(name, XIAOTAI_EVENT_PRESENCE_CHANGED) && args && args->value)
        ++presence_events;
    if (name && !strcmp(name, XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED)) {
        ++notices;
        if (err == XIAOTAI_ERR_NO_MEM) ++lost_notices;
    }
    return err;
}

static void send_hint(const char *json)
{
    const size_t parts[] = {5, strlen(json) - 5};
    assert(!xiaotai_mqtt_host_message(book_mqtt, book_topic, json, strlen(json), 1, 8, false, false, parts, 2));
    assert(!xiaotai_mqtt_host_flush(book_mqtt, 3000));
}

static xiaotai_ui_snapshot_t await_book(unsigned n)
{
    const int64_t until = xiaotai_time_us() + 4000000;
    while (commit_successes < n && xiaotai_time_us() < until) xiaotai_delay_ms(2);
    assert(commit_successes == n);
    return book_snapshot();
}

static void start_contacts_e2e(void)
{
    book_reply = original;
    start_book(BOOK_E2E);
    assert(book_mqtt && book_topic[0] && g_http_contacts == 1);
    xiaotai_signal_give(&g_bus_release);
    assert(wait_snap(snap_resident_with_contacts, NULL, 3000));
    assert(await_book(1).wechat_count == 1);
}

static void noop(void *ctx) { (void)ctx; }

static void full_queue_hint(void)
{
    assert(!xiaotai_run(owner_pause_cb, NULL));
    assert(xiaotai_signal_take(&g_owner_pause_entered, 3000));
    xiaotai_err_t err;
    do { err = xiaotai_run(noop, NULL); } while (!err);
    assert(err == XIAOTAI_ERR_NO_MEM);
    send_hint(brief);
    assert(lost_notices && g_http_contacts == 1);
    xiaotai_signal_give(&g_owner_pause_release);
}

static bool has_history(const xiaotai_ui_snapshot_t *s)
{
    return s->call.state == XIAOTAI_UI_CALL_IDLE && s->recent_calls_count == 1;
}

static void missed_call(void)
{
    xiaotai_cloud_service_call_signal call = {
        .online_generation = g_last_online_gen, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .caller_id = "desk", .room_id = "room-book",
    };
    assert(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &call, sizeof call));
    assert(wait_snap(snap_ringing, NULL, 3000));
    call.kind = XIAOTAI_CLOUD_SERVICE_CALL_CANCEL;
    assert(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &call, sizeof call));
    assert(wait_snap(has_history, NULL, 3000));
}

/* Stop at the voice tool result, before sending an RTC reply or dialing. */
static const char *expected_match;
static xiaotai_cloud_ai_channel expected_channel;
static unsigned replies;

xiaotai_err_t __real_xiaotai_cloud_ai_tool_reply(const xiaotai_cloud_ai_message *, bool, int32_t,
    const char *, const char *, xiaotai_cloud_ai_channel, const char *, const char *, xiaotai_cloud_ai_packet *);
xiaotai_err_t __wrap_xiaotai_cloud_ai_tool_reply(const xiaotai_cloud_ai_message *request, bool ok, int32_t code,
    const char *status, const char *message, xiaotai_cloud_ai_channel channel, const char *id,
    const char *name, xiaotai_cloud_ai_packet *out)
{
    if (book_case != BOOK_E2E)
        return __real_xiaotai_cloud_ai_tool_reply(request, ok, code, status, message, channel, id, name, out);
    assert(ok == (expected_match != NULL));
    if (ok) {
        assert(name && expected_match && !strcmp(name, expected_match) && channel == expected_channel);
        if (channel == XIAOTAI_CLOUD_AI_CHANNEL_DEVICE) assert(id && !strcmp(id, "desk"));
    } else assert(status && !strcmp(status, "not_found"));
    ++replies;
    return XIAOTAI_ERR_BUSY;
}

static void voice_match(const char *spoken, const char *expected, xiaotai_cloud_ai_channel channel)
{
    xiaotai_cloud_ai_packet packet;
    assert(!xiaotai_cloud_ai_submit(&packet));
    xiaotai_cloud_service_rtc_command_event cmd = {.generation = 17, .word = packet.word};
    const int len = snprintf((char *)cmd.data, sizeof cmd.data,
        "{\"jsonrpc\":\"2.0\",\"id\":\"book\",\"method\":\"device_action\","
        "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"%s\"}}}", spoken);
    assert(len > 0 && (size_t)len < sizeof cmd.data);
    cmd.size = (uint16_t)len;
    expected_match = expected;
    expected_channel = channel;
    const unsigned before = replies;
    assert(!xiaotai_live_feed_rtc_command(&cmd));
    assert(replies == before + 1);
}

static void check_voice(void *ctx)
{
    (void)ctx;
    live_start_fixture.ai_listening(17);
    voice_match("Kitchen", NULL, XIAOTAI_CLOUD_AI_CHANNEL_AUTO);
    voice_match(" studio ", "Studio", XIAOTAI_CLOUD_AI_CHANNEL_DEVICE);
    voice_match("Bob", "Bob", XIAOTAI_CLOUD_AI_CHANNEL_WECHAT);
    live_start_fixture.ai_listening(0);
    xiaotai_signal_give(&g_sync_sig);
}

/* Keep the snapshot's generation and revision fixed. Only lock contention
 * is transient, so a stale generation or an unexpected result fails at once. */
#define EXPECT_BOOK_READ(call, expected) do {                                       \
    const int64_t read_deadline = xiaotai_time_us() + 1000000;                      \
    xiaotai_err_t read_result;                                                      \
    while ((read_result = (call)) == XIAOTAI_ERR_BUSY &&                            \
           xiaotai_time_us() < read_deadline)                                       \
        xiaotai_delay_ms(1);                                                        \
    assert(read_result == (expected));                                              \
} while (0)

static void test_contacts_e2e(void)
{
    start_contacts_e2e();
    missed_call();
    const xiaotai_ui_snapshot_t before = book_snapshot();
    xiaotai_ui_contact_id_t device, chat;
    EXPECT_BOOK_READ(xiaotai_ui_contact_id(before.contacts_generation, XIAOTAI_UI_CONTACT_DEVICE,
                                           0, &device), XIAOTAI_OK);
    EXPECT_BOOK_READ(xiaotai_ui_contact_id(before.contacts_generation, XIAOTAI_UI_CONTACT_WECHAT,
                                           0, &chat), XIAOTAI_OK);
    /* ④a currently recognizes only callers_update on the notify subscription. */
    send_hint("{\"type\":\"contacts_update\",\"payload\":{}}");
    assert(!notices);
    full_queue_hint();
    const xiaotai_ui_snapshot_t same = await_book(2);
    assert(same.revision != before.revision && same.contacts_generation == before.contacts_generation);
    assert(same.wechat_contacts_revision == before.wechat_contacts_revision);
    assert(same.recent_calls_revision == before.recent_calls_revision);

    book_reply = moved;
    commit_faults = 2;
    send_hint(DEVICE_HINT("update"));
    assert(xiaotai_signal_take(&g_bus_done, 3000));
    const xiaotai_ui_snapshot_t after = await_book(3);
    assert(g_http_contacts == 3 && commit_attempts == 5);
    assert(after.revision != same.revision && after.contacts_generation != same.contacts_generation);
    assert(after.wechat_contacts_revision != same.wechat_contacts_revision && after.wechat_count == 2);
    assert(after.recent_calls_revision != same.recent_calls_revision && after.device_count == 2);
    uint16_t index;
    xiaotai_ui_contact_t row;
    xiaotai_ui_wechat_contact_t wx;
    EXPECT_BOOK_READ(xiaotai_ui_find_contact(after.contacts_generation, XIAOTAI_UI_CONTACT_DEVICE,
                                             &device, &index), XIAOTAI_OK);
    assert(index == 1);
    EXPECT_BOOK_READ(xiaotai_ui_contact(after.contacts_generation, index, &row), XIAOTAI_OK);
    assert(!strcmp(row.name, "Studio"));
    EXPECT_BOOK_READ(xiaotai_ui_find_contact(after.contacts_generation, XIAOTAI_UI_CONTACT_WECHAT,
                                             &chat, &index), XIAOTAI_OK);
    assert(index == 1);
    EXPECT_BOOK_READ(xiaotai_ui_wechat_contact(after.wechat_contacts_revision, index, &wx), XIAOTAI_OK);
    assert(!strcmp(wx.name, "Bob"));
    xiaotai_ui_recent_call_t recent;
    EXPECT_BOOK_READ(xiaotai_ui_recent_call(after.recent_calls_revision, 0, &recent), XIAOTAI_OK);
    assert(recent.contact_index_valid && recent.contact_index == 1 && !strcmp(recent.peer, "Studio"));
    assert(!xiaotai_run(check_voice, NULL) && xiaotai_signal_take(&g_sync_sig, 3000));

    book_reply = BOOK_JSON(PEER("other", "Hall") "," CHAT("friend", "Bob"));
    send_hint(DEVICE_HINT("delete"));
    const xiaotai_ui_snapshot_t removed = await_book(4);
    EXPECT_BOOK_READ(xiaotai_ui_find_contact(removed.contacts_generation, XIAOTAI_UI_CONTACT_DEVICE,
                                             &device, &index), XIAOTAI_ERR_NOT_FOUND);
    EXPECT_BOOK_READ(xiaotai_ui_recent_call(removed.recent_calls_revision, 0, &recent), XIAOTAI_OK);
    assert(!recent.contact_index_valid);
    book_reply = original;
    send_hint(DEVICE_HINT("add"));
    const xiaotai_ui_snapshot_t restored = await_book(5);
    EXPECT_BOOK_READ(xiaotai_ui_recent_call(restored.recent_calls_revision, 0, &recent), XIAOTAI_OK);
    assert(recent.contact_index_valid && !recent.contact_index && !strcmp(recent.peer, "Kitchen"));
    reset_harness();
    assert(!held_devices && !held_routes);
}

/* Hold the injected failure until the owner has processed the event under
 * test. The retry clock starts only after the worker returns from commit. */
static void gate_failed_commit(xiaotai_err_t err)
{
    commit_error = err;
    gate_commit = true;
    commit_faults = 1;
}

static void release_commit_after_events(void)
{
    assert(!xiaotai_run(owner_sync_barrier_cb, NULL));
    assert(xiaotai_signal_take(&g_sync_sig, 3000));
    xiaotai_signal_give(&g_bus_release);
}

static void test_pending_update(void)
{
    start_contacts_e2e();
    gate_failed_commit(XIAOTAI_ERR_TIMEOUT);
    book_reply = moved;
    send_hint(brief);
    assert(xiaotai_signal_take(&g_bus_done, 3000));
    book_reply = BOOK_JSON(PEER("desk", "Latest"));
    send_hint(DEVICE_HINT("update"));
    const int64_t start = xiaotai_time_us();
    release_commit_after_events();
    const xiaotai_ui_snapshot_t latest = await_book(3);
    assert(g_http_contacts == 3 && commit_attempts == 4);
    assert(xiaotai_time_us() - start >= 50000);
    xiaotai_ui_contact_t row;
    assert(!latest.wechat_count);
    EXPECT_BOOK_READ(xiaotai_ui_contact(latest.contacts_generation, 0, &row), XIAOTAI_OK);
    assert(!strcmp(row.name, "Latest"));
    reset_harness();
    assert(!held_devices && !held_routes);
}

#undef EXPECT_BOOK_READ

static void test_commit_exhaust(void)
{
    start_contacts_e2e();
    xiaotai_live_start_set_contacts_retry_base_ms(80);
    commit_faults = 4;
    book_reply = moved;
    const int64_t start = xiaotai_time_us();
    send_hint(brief);
    assert(await_book(2).device_count == 2);
    assert(g_http_contacts == 3 && commit_attempts == 6);
    assert(xiaotai_time_us() - start >= 350000);
    reset_harness();
    assert(!held_devices && !held_routes);
}

static void test_commit_reconnect(void)
{
    start_contacts_e2e();
    gate_failed_commit(XIAOTAI_ERR_BUSY);
    book_reply = moved;
    send_hint(brief);
    assert(xiaotai_signal_take(&g_bus_done, 3000));
    book_reply = original;
    const xiaotai_args_t up = {.value = 1};
    assert(!xiaotai_event_emit("presence.changed", NULL, NULL, 0));
    assert(!xiaotai_event_emit("presence.changed", &up, NULL, 0));
    release_commit_after_events();
    assert(await_book(2).device_count == 1);
    assert(g_http_contacts == 3 && commit_attempts == 3);
    reset_harness();
    assert(!held_devices && !held_routes);
}
