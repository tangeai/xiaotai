// SPDX-License-Identifier: MIT
#pragma once
/* Contact replays and route capture shared with the v3 contract tests. */
static unsigned s_v3_voip_by_ref_calls;
static xiaotai_cloud_service_wechat_ref s_v3_last_wx_ref;
static uint8_t s_v3_last_wx_dir;
static unsigned s_v3_contacts_refresh_calls;

static xiaotai_err_t v3_voip_call_by_ref(xiaotai_cloud_service_session *cs,
                                         xiaotai_cloud_service_wechat_ref ref,
                                         uint8_t dir, uint64_t attempt)
{
    assert(!xiaotai_on_owner());
    (void)cs;
    (void)attempt;
    ++s_v3_voip_by_ref_calls;
    s_v3_last_wx_ref = ref;
    s_v3_last_wx_dir = dir;
    attempt_owner = cs;
    occupied_attempt = attempt;
    wx_attempt = attempt;
    return XIAOTAI_OK;
}

static xiaotai_err_t v3_contacts_refresh(void *ctx)
{
    (void)ctx;
    ++s_v3_contacts_refresh_calls;
    return XIAOTAI_OK;
}

static xiaotai_ui_snapshot_t commit_contacts(const xiaotai_cloud_service_contact *rows, size_t count,
                                             uint64_t route_generation)
{
    xiaotai_cloud_service_wechat_entry routes[3] = {0};
    size_t n = 0;
    for (size_t i = 0; i < count; ++i) {
        if (rows[i].source != XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT) continue;
        assert(n < 3);
        routes[n].ref = (xiaotai_cloud_service_wechat_ref){{route_generation, n + 1}};
        strcpy(routes[n].name, rows[i].name);
        routes[n].peer_video = rows[i].peer_video;
        ++n;
    }
    assert(!live_contacts_commit(live_contacts_begin(1), rows, count, routes, n));
    return snap_now();
}

static xiaotai_ui_contact_id_t read_contact_id(uint64_t book, uint8_t channel, uint16_t index)
{
    xiaotai_ui_contact_id_t id = {0}, zero = {0};
    assert(!xiaotai_ui_contact_id(book, channel, index, &id));
    assert(memcmp(&id, &zero, sizeof id));
    uint16_t found = UINT16_MAX;
    assert(!xiaotai_ui_find_contact(book, channel, &id, &found) && found == index);
    return id;
}

static void expect_lookup_error(uint64_t book, uint8_t channel, const xiaotai_ui_contact_id_t *id,
                                xiaotai_err_t expected)
{
    uint16_t index = UINT16_MAX;
    assert(xiaotai_ui_find_contact(book, channel, id, &index) == expected);
    assert(index == UINT16_MAX);
}

static void test_contact_id_errors(uint64_t book, const xiaotai_ui_contact_id_t *id)
{
    const uint8_t device = XIAOTAI_UI_CONTACT_DEVICE;
    xiaotai_ui_contact_id_t out = *id;
    assert(xiaotai_ui_contact_id(book, device, 0, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_contact_id(book, 2, 0, &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_contact_id(0, device, 0, &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_contact_id(book, device, 2, &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_contact_id(book, XIAOTAI_UI_CONTACT_WECHAT, 2, &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_find_contact(book, device, id, NULL) == XIAOTAI_ERR_INVALID_ARG);
    expect_lookup_error(book, device, NULL, XIAOTAI_ERR_INVALID_ARG);
    expect_lookup_error(book, 2, id, XIAOTAI_ERR_INVALID_ARG);
    expect_lookup_error(0, device, id, XIAOTAI_ERR_INVALID_ARG);
    expect_lookup_error(book, device, &(xiaotai_ui_contact_id_t){0}, XIAOTAI_ERR_INVALID_ARG);
    for (size_t i = 0; i < sizeof id->opaque; ++i) {
        xiaotai_ui_contact_id_t corrupt = *id;
        corrupt.opaque[i] ^= 1U;
        expect_lookup_error(book, device, &corrupt, XIAOTAI_ERR_INVALID_ARG);
    }
    live_lock_acquire();
    assert(xiaotai_ui_contact_id(book, device, 1, &out) == XIAOTAI_ERR_BUSY);
    expect_lookup_error(book, device, id, XIAOTAI_ERR_BUSY);
    live_lock_release();
    assert(!memcmp(&out, id, sizeof out));
}

static void test_partial_contact_ids(const xiaotai_ui_contact_id_t *device_id,
                                     const xiaotai_ui_contact_id_t *chat_id)
{
    const uint8_t device = XIAOTAI_UI_CONTACT_DEVICE, chat = XIAOTAI_UI_CONTACT_WECHAT;
    xiaotai_cloud_service_contact rows[65] = {0};
    for (unsigned i = 0; i < 65; ++i) snprintf(rows[i].id, sizeof rows[i].id, "unit-%u", i);
    strcpy(rows[LIVE_MAX_DEVICES].id, "shared");
    assert(!xiaotai_live_set_contacts(rows, LIVE_MAX_DEVICES + 1));
    uint64_t book = snap_now().contacts_generation;
    read_contact_id(book, device, LIVE_MAX_DEVICES - 1);
    expect_lookup_error(book, device, device_id, XIAOTAI_ERR_INVALID_STATE);

    /* At the service limit the ticketed commit carries no overflow stats. */
    assert(!live_contacts_commit(live_contacts_begin(1), rows, 64, NULL, 0));
    book = snap_now().contacts_generation;
    read_contact_id(book, device, 0);
    expect_lookup_error(book, device, device_id, XIAOTAI_ERR_INVALID_STATE);
    const xiaotai_cloud_service_contact_stats stats = {.count = 1, .dropped = 1, .devices = 2};
    assert(!xiaotai_live_set_book(rows, 1, &stats));
    book = snap_now().contacts_generation;
    read_contact_id(book, device, 0);
    expect_lookup_error(book, device, device_id, XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_live_set_contacts(rows, 1));
    book = snap_now().contacts_generation;
    assert(live_contacts_begin(1));
    read_contact_id(book, device, 0);
    expect_lookup_error(book, device, device_id, XIAOTAI_ERR_INVALID_STATE);
    live_contacts_cancel();
    expect_lookup_error(book, device, device_id, XIAOTAI_ERR_NOT_FOUND);

    /* An extra route has no stable identity, even with the same display name. */
    rows[0].source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT;
    const xiaotai_cloud_service_wechat_entry routes[] = {
        {.name = "Sam", .ref = {{33, 1}}}, {.name = "Sam", .ref = {{33, 2}}},
    };
    assert(!live_contacts_commit(live_contacts_begin(1), rows, 1, routes, 2));
    book = snap_now().contacts_generation;
    xiaotai_ui_contact_id_t out = read_contact_id(book, chat, 0);
    const xiaotai_ui_contact_id_t saved = out;
    assert(xiaotai_ui_contact_id(book, chat, 1, &out) == XIAOTAI_ERR_INVALID_STATE);
    assert(!memcmp(&out, &saved, sizeof out));
    expect_lookup_error(book, chat, chat_id, XIAOTAI_ERR_INVALID_STATE);
}

static void test_contact_ids(void)
{
    boot_env(5000, 5000);
    assert(!xiaotai_live_refresh_net_snapshot());
    xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 10};
    assert(!xiaotai_live_set_binding(&bound));
    settle();
    const uint8_t device = XIAOTAI_UI_CONTACT_DEVICE, chat = XIAOTAI_UI_CONTACT_WECHAT;
    xiaotai_cloud_service_contact rows[] = {
        {.id = "shared", .name = "Sam"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "shared", .name = "Sam"},
        {.id = "other", .name = "Sam"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "other", .name = "Sam"},
    };
    const uint64_t first = commit_contacts(rows, 4, 1).contacts_generation;
    const xiaotai_ui_contact_id_t d = read_contact_id(first, device, 0);
    const xiaotai_ui_contact_id_t w = read_contact_id(first, chat, 0);
    assert(memcmp(&d, &w, sizeof d));
    test_contact_id_errors(first, &d);
    expect_lookup_error(first, device, &w, XIAOTAI_ERR_INVALID_ARG);
    expect_lookup_error(first, chat, &d, XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_live_set_binding(&bound));
    settle();
    assert(commit_contacts(rows, 4, 2).contacts_generation == first);
    xiaotai_cloud_service_contact moved[] = {rows[2], rows[3], rows[0], rows[1]};
    strcpy(moved[2].name, "Office");
    strcpy(moved[3].name, "Alex");
    uint64_t book = commit_contacts(moved, 4, 3).contacts_generation;
    assert(book != first);
    xiaotai_ui_contact_id_t out = d;
    assert(xiaotai_ui_contact_id(first, chat, 0, &out) == XIAOTAI_ERR_INVALID_STATE);
    assert(!memcmp(&d, &out, sizeof d));
    expect_lookup_error(first, chat, &w, XIAOTAI_ERR_INVALID_STATE);
    out = read_contact_id(book, chat, 1);
    assert(!memcmp(&w, &out, sizeof w));
    out = read_contact_id(book, device, 1);
    assert(!memcmp(&d, &out, sizeof d));
    strcpy(moved[2].id, "replacement");
    book = commit_contacts(moved, 3, 4).contacts_generation;
    expect_lookup_error(book, device, &d, XIAOTAI_ERR_NOT_FOUND);
    expect_lookup_error(book, chat, &w, XIAOTAI_ERR_NOT_FOUND);
    expect_lookup_error(book, chat, &d, XIAOTAI_ERR_INVALID_ARG);
    test_partial_contact_ids(&d, &w);

    assert(!xiaotai_live_set_online(false, 0));
    assert(!xiaotai_live_set_online(true, 1));
    settle();
    book = commit_contacts(rows, 4, 5).contacts_generation;
    out = read_contact_id(book, chat, 0);
    assert(!memcmp(&w, &out, sizeof w));
    const uint64_t pending = live_contacts_begin(1);
    assert(!xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_UNBOUND}));
    settle();
    expect_lookup_error(book, chat, &w, XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_live_set_binding(&bound));
    settle();
    assert(live_contacts_commit(pending, NULL, 0, NULL, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_contact_id(book, device, 0, &out) == XIAOTAI_ERR_INVALID_STATE);
    const uint64_t rebound = commit_contacts(rows, 4, 6).contacts_generation;
    assert(rebound != book);
    expect_lookup_error(rebound, device, &d, XIAOTAI_ERR_INVALID_STATE);
    expect_lookup_error(rebound, chat, &w, XIAOTAI_ERR_INVALID_STATE);
    out = read_contact_id(rebound, device, 0);
    assert(memcmp(&out, &d, sizeof d));
    ++bound.generation;
    assert(!xiaotai_live_set_binding(&bound));
    settle();
    book = commit_contacts(rows, 4, 7).contacts_generation;
    expect_lookup_error(book, device, &out, XIAOTAI_ERR_INVALID_STATE);

    /* A hot runtime reset can repeat the initial binding generation. */
    boot_env(5000, 5000);
    assert(!xiaotai_live_refresh_net_snapshot());
    assert(!xiaotai_live_set_binding(&bound));
    settle();
    book = commit_contacts(rows, 4, 1).contacts_generation;
    expect_lookup_error(book, chat, &w, XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_ui_contact_id(first, chat, 0, &out) == XIAOTAI_ERR_INVALID_STATE);
}

static void dial_contact(uint8_t action, uint16_t index, uint64_t book)
{
    xiaotai_ui_request_t req = make_req(action, book);
    req.value = index;
    assert(!xiaotai_ui_post(&req));
    settle();
    assert(call_dialing());
}

static void test_recent_contacts(bool reorder, bool remove_device)
{
    boot_env(5000, 5000);
    assert(!xiaotai_live_refresh_net_snapshot());
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.voip_call_by_ref = v3_voip_call_by_ref;
    ops.voip_cancel = wx_cancel;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(void *)&g_cloud, &ops);
    /* Same ID on both channels and identical names within each channel. */
    xiaotai_cloud_service_contact rows[] = {
        {.id = "other", .name = "Desk"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "other", .name = "Sam"},
        {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT, .id = "shared", .name = "Sam"},
        {.id = "shared", .name = "Desk"},
    };
    const uint64_t book = commit_contacts(rows + 2, 2, 10).contacts_generation;
    dial_contact(XIAOTAI_UI_DIAL, 0, book);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    dial_contact(XIAOTAI_UI_WECHAT_AUDIO_DIAL, 0, book);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    const xiaotai_ui_snapshot_t before = snap_now();
    assert(before.recent_calls_count == 2);
    if (reorder) {
        strcpy(rows[2].name, "Alex");
        strcpy(rows[3].name, "Study");
    }
    const xiaotai_ui_snapshot_t after = commit_contacts(rows + (reorder ? 0 : 2),
                                                       (reorder ? 4 : 2) - remove_device, 11);
    if (!reorder && !remove_device) {
        assert(after.contacts_generation == book);
        assert(after.wechat_contacts_revision == before.wechat_contacts_revision);
        assert(after.recent_calls_revision == before.recent_calls_revision);
    } else {
        assert(after.contacts_generation != book && after.recent_calls_revision != before.recent_calls_revision);
        assert(after.wechat_contacts_revision != before.wechat_contacts_revision);
        const xiaotai_ui_request_t stale = make_req(XIAOTAI_UI_WECHAT_AUDIO_DIAL, book);
        assert(xiaotai_ui_post(&stale) == XIAOTAI_ERR_INVALID_STATE);
    }
    xiaotai_ui_recent_call_t chat, device;
    assert(!xiaotai_ui_recent_call(after.recent_calls_revision, 0, &chat));
    assert(!xiaotai_ui_recent_call(after.recent_calls_revision, 1, &device));
    assert(chat.is_wechat && chat.contact_index_valid && chat.contact_index == reorder);
    assert(!strcmp(chat.peer, rows[2].name));
    assert(!device.is_wechat && device.contact_index_valid == !remove_device);
    assert(!strcmp(device.peer, rows[3].name));
    if (!remove_device) {
        assert(device.contact_index == reorder);
        dial_contact(XIAOTAI_UI_DIAL, device.contact_index, after.contacts_generation);
        assert(!strcmp(g_cloud.last_dial_peer, "shared"));
        view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    }
    dial_contact(XIAOTAI_UI_WECHAT_AUDIO_DIAL, chat.contact_index, after.contacts_generation);
    assert(s_v3_last_wx_ref.opaque[0] == 11 && s_v3_last_wx_ref.opaque[1] == (reorder ? 2U : 1U));
    /* A refresh while dialing must not leave a stale index at hangup. */
    const xiaotai_cloud_service_contact swapped[] = {rows[2], rows[3], rows[1], rows[0]};
    const xiaotai_ui_snapshot_t moved = commit_contacts(swapped, 4, 12);
    assert(moved.contacts_generation != after.contacts_generation);
    strcpy(rows[2].name, "New name");
    commit_contacts(rows + 2, 2, 13);
    view_post(XIAOTAI_UI_HANGUP, snap_now().call.generation);
    assert(!xiaotai_ui_recent_call(snap_now().recent_calls_revision, 0, &chat));
    assert(chat.contact_index_valid && !chat.contact_index && !strcmp(chat.peer, "New name"));

    /* A capability-only change updates the book but leaves the call rows intact. */
    const xiaotai_ui_snapshot_t original = snap_now();
    rows[2].peer_video = matching_peer();
    const xiaotai_ui_snapshot_t video = commit_contacts(rows + 2, 2, 14);
    assert(video.contacts_generation != original.contacts_generation);
    assert(video.recent_calls_revision == original.recent_calls_revision);
    /* Reusing the slot and display name for someone else cannot restore a callback. */
    strcpy(rows[2].id, "replacement");
    const xiaotai_ui_snapshot_t removed = commit_contacts(rows + 2, 2, 15);
    assert(removed.contacts_generation != video.contacts_generation);
    assert(!xiaotai_ui_recent_call(removed.recent_calls_revision, 0, &chat));
    assert(!chat.contact_index_valid && !strcmp(chat.peer, "New name"));
    assert(!xiaotai_ui_recent_call(removed.recent_calls_revision, removed.recent_calls_count - 1, &device));
    assert(!device.is_wechat && device.contact_index_valid && !device.contact_index);
}

/* Asks the AI to call `name`; `action` picks the kind of contact it may be. */
static void ai161_say_call(uint64_t ai_rtc, const char *action, const char *name)
{
    char json[320];
    snprintf(json, sizeof json,
             "{\"jsonrpc\":\"2.0\",\"id\":\"book\",\"method\":\"device_action\","
             "\"params\":{\"name\":\"%s\",\"arguments\":{\"contact_name\":\"%s\",\"call_type\":\"audio\"}}}",
             action, name);
    feed_ai(ai_rtc, json);
    settle();
}

static bool ai161_refused_as_ambiguous(void)
{
    return snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE && snap_now().call.state == XIAOTAI_UI_CALL_IDLE &&
           strstr(g_cloud.last_cmd_payload, "\"status\":\"ambiguous_target\"") != NULL;
}
