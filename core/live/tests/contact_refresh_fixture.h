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
