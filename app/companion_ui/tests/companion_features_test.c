// SPDX-License-Identifier: MIT
#include "companion_ui_internal.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>
#include <string.h>

static xiaotai_signal_t done;
static xiaotai_ui_snapshot_t snap;
static unsigned posts;
static uint8_t last;
static bool ai, phone, contacts, room, menu, video;
static bool device_row, wechat_row;
static char page[32];

xiaotai_err_t fixture_snapshot(xiaotai_ui_snapshot_t *out)
{
    *out = snap;
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_post(const xiaotai_ui_request_t *req)
{
    ++posts;
    last = req->action;
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_device(uint64_t generation, uint16_t index, xiaotai_ui_contact_t *out)
{
    assert(generation == snap.contacts_generation && index == 0);
    *out = (xiaotai_ui_contact_t){.video_dir = XIAOTAI_UI_CALL_VIDEO_SENDRECV};
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_wechat(uint64_t revision, uint16_t index, xiaotai_ui_wechat_contact_t *out)
{
    assert(revision == snap.wechat_contacts_revision && index == 0);
    *out = (xiaotai_ui_wechat_contact_t){0};
    out->reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] = XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    return XIAOTAI_OK;
}

static void capture(const xiaotai_view_t *view, void *ctx)
{
    (void)ctx;
    if (view->layer != XIAOTAI_LAYER_PAGE || (view->flags & XIAOTAI_VIEW_DISMISS)) return;
    companion_copy(page, sizeof page, view->id);
    video = (view->flags & XIAOTAI_VIEW_VIDEO) != 0;
    if (!strcmp(page, "contacts")) {
        device_row = wechat_row = false;
        for (size_t i = 0; i < view->item_count; ++i) {
            const char *intent = view->items[i].intent;
            assert(intent);
            device_row |= !strcmp(intent, COMP_INTENT_CALL_DEVICE);
            wechat_row |= !strcmp(intent, COMP_INTENT_CALL_WECHAT);
        }
    }
    if (strcmp(page, "home")) return;
    ai = phone = contacts = room = menu = false;
    for (size_t i = 0; i < view->item_count; ++i) {
        const char *intent = view->items[i].intent;
        assert(intent);
        contacts |= !strcmp(intent, COMP_INTENT_NAV_CONTACTS);
        room |= !strcmp(intent, COMP_INTENT_NAV_ROOM_MENU);
    }
    for (size_t i = 0; i < view->action_count; ++i) {
        const char *intent = view->actions[i].intent;
        assert(intent);
        ai |= !strcmp(intent, COMP_INTENT_AI_START);
        phone |= !strcmp(intent, COMP_INTENT_CALL_QUICK);
        menu |= !strcmp(intent, COMP_INTENT_NAV_MENU);
    }
}

static void check_action(uint8_t action, bool enabled)
{
    const unsigned before = posts;
    const xiaotai_err_t err = companion_post_action(action, 1, 0, 0, NULL);
    assert(posts == before + (unsigned)enabled);
    assert(enabled ? !err && last == action : err == XIAOTAI_ERR_NOT_SUPPORTED);
}

static void check_session(const char *expected, bool enabled, bool picture)
{
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_AUTO));
    assert(!strcmp(page, enabled ? expected : "home"));
    assert(video == (enabled && picture));
}

static void verify(void *ctx)
{
    (void)ctx;
    const bool calls = XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_VIDEO_CALL || XIAOTAI_FEATURE_WECHAT;
    xiaotai_view_set_sink(capture, NULL);
    snap.binding.state = XIAOTAI_UI_BOUND;
    snap.online = snap.resident = true;
    snap.actions = UINT64_MAX;
    snap.contacts_generation = snap.wechat_contacts_revision = 1;
    snap.device_count = snap.wechat_count = 1;
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_HOME));
    assert(menu && ai == XIAOTAI_FEATURE_AI_TALK && room == XIAOTAI_FEATURE_ROOM);
    assert(phone == calls && contacts == calls);
    posts = 0;
    assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_CONTACTS) ==
           (calls ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED));
    assert(device_row == (XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_VIDEO_CALL));
    assert(wechat_row == XIAOTAI_FEATURE_WECHAT);
    assert(posts == (unsigned)calls && (!calls || last == XIAOTAI_UI_CONTACTS_REFRESH));
    assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_RECENT_CALLS) ==
           (calls ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED));
    posts = 0;
    assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_ROOM_MENU) ==
           (XIAOTAI_FEATURE_ROOM ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED));
    assert(posts == XIAOTAI_FEATURE_ROOM && (!posts || last == XIAOTAI_UI_ROOM_SYNC));

    check_action(XIAOTAI_UI_DIAL, XIAOTAI_FEATURE_CALL);
    check_action(XIAOTAI_UI_VIDEO_DIAL, XIAOTAI_FEATURE_VIDEO_CALL);
    check_action(XIAOTAI_UI_WECHAT_AUDIO_DIAL, XIAOTAI_FEATURE_WECHAT);
    check_action(XIAOTAI_UI_WECHAT_VIDEO_DIAL, XIAOTAI_FEATURE_WECHAT && XIAOTAI_FEATURE_VIDEO_CALL);
    check_action(XIAOTAI_UI_ANSWER, calls);
    check_action(XIAOTAI_UI_AI_START, XIAOTAI_FEATURE_AI_TALK);
    check_action(XIAOTAI_UI_ROOM_TALK, XIAOTAI_FEATURE_ROOM);
    check_action(XIAOTAI_UI_VIEW_CLOSE, XIAOTAI_FEATURE_LIVE_VIEW);
    check_action(XIAOTAI_UI_CALL_VIDEO_ROTATE, XIAOTAI_FEATURE_VIDEO_CALL);
    assert(!!companion_dial_action(UINT64_MAX, false, COMP_PRESENCE_UNKNOWN, true,
                                   XIAOTAI_UI_CALL_VIDEO_RECVONLY) == XIAOTAI_FEATURE_VIDEO_CALL);

    snap.call.state = XIAOTAI_UI_CALL_TALKING;
    snap.call.generation = 7;
    check_session("call.active", XIAOTAI_FEATURE_CALL, false);
    snap.call_is_wechat = true;
    check_session("call.active", XIAOTAI_FEATURE_WECHAT, false);
    snap.call_is_wechat = false;
    snap.call.video_dir = snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    check_session("call.active", XIAOTAI_FEATURE_VIDEO_CALL, true);
    snap.call = (xiaotai_ui_call_t){0};
    snap.call_video_dir = 0;
    snap.view_video = true;
    snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
    check_session("live.view", XIAOTAI_FEATURE_LIVE_VIEW, true);
    snap.view.state = XIAOTAI_UI_SESSION_IDLE;
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    check_session("room.active", XIAOTAI_FEATURE_ROOM, false);
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    check_session("ai.talk", XIAOTAI_FEATURE_AI_TALK, false);
    snap.ai.state = XIAOTAI_UI_SESSION_IDLE;

    posts = 0;
    size_t n;
    assert(!xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_PRESSED, 100, &n));
    assert(!xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_RELEASED, 150, &n));
    assert(!xiaotai_companion_ui_poll_keys(0, 550, &n));
    assert(posts == XIAOTAI_FEATURE_AI_TALK && (!posts || last == XIAOTAI_UI_AI_START));
    xiaotai_signal_give(&done);
}

int main(void)
{
    xiaotai_application_t app;
    const xiaotai_application_t *apps[] = {&app};
    assert(!xiaotai_signal_init(&done));
    assert(!xiaotai_companion_ui_app(&app));
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){.applications = apps, .application_count = 1}));
    assert(!xiaotai_run(verify, NULL));
    assert(xiaotai_signal_take(&done, 5000));
    xiaotai_framework_reset();
    xiaotai_companion_ui_reset();
    xiaotai_signal_deinit(&done);
    return 0;
}
