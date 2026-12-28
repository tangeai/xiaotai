// SPDX-License-Identifier: MIT
#include "companion_ui_internal.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <string.h>

static xiaotai_signal_t done;
static xiaotai_view_t page;
static unsigned posts;
static uint8_t action;
static xiaotai_ui_snapshot_t snap;

xiaotai_err_t fixture_snapshot(xiaotai_ui_snapshot_t *out)
{
    *out = snap;
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_post(const xiaotai_ui_request_t *req)
{
    ++posts;
    action = req->action;
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_recent(uint64_t rev, uint16_t i, xiaotai_ui_recent_call_t *out)
{
    assert(rev == 1 && i == 0);
    *out = (xiaotai_ui_recent_call_t){.is_wechat = true};
    return XIAOTAI_OK;
}

static void capture(const xiaotai_view_t *view, void *ctx)
{
    (void)ctx;
    if (view->layer == XIAOTAI_LAYER_PAGE && !(view->flags & XIAOTAI_VIEW_DISMISS)) page = *view;
}

static void verify(void *ctx)
{
    (void)ctx;
    xiaotai_view_set_sink(capture, NULL);
    snap.binding.state = XIAOTAI_UI_BOUND;
    snap.online = true;
    snap.wechat_count = 1;
    snap.recent_calls_count = snap.recent_calls_revision = 1;
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_CONTACTS));
    assert(page.item_count == 1 && !strcmp(page.items[0].label, "暂无联系人") && !page.items[0].intent);
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_RECENT_CALLS));
    assert(page.item_count == 1 && !strcmp(page.items[0].label, "暂无通话记录") && !page.items[0].intent);
    assert(xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_ROOM_MENU) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_HOME));
    for (size_t i = 0; i < page.item_count; ++i)
        assert(strcmp(page.items[i].intent, COMP_INTENT_NAV_ROOM_MENU));

    /* Stale optional sessions must not capture the main key. */
    for (unsigned i = 0; i < 2; ++i) {
        snap.room.state = i ? XIAOTAI_UI_SESSION_IDLE : XIAOTAI_UI_SESSION_ACTIVE;
        snap.view.state = i ? XIAOTAI_UI_SESSION_ACTIVE : XIAOTAI_UI_SESSION_IDLE;
        posts = 0;
        size_t n;
        uint32_t now = 100 + i * 1000;
        assert(!xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_PRESSED, now, &n));
        assert(!xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_RELEASED, now + 50, &n));
        assert(!xiaotai_companion_ui_poll_keys(0, now + 450, &n));
        assert(posts == 1 && action == XIAOTAI_UI_AI_START);
    }
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    snap.call.generation = 7;
    assert(!xiaotai_companion_ui_navigate(XIAOTAI_COMPANION_PAGE_AUTO));
    assert(!strcmp(page.id, "call.active"));
    const uint64_t dial = UINT64_C(1) << XIAOTAI_UI_VIDEO_DIAL;
    assert(!companion_dial_action(dial, false, COMP_PRESENCE_UNKNOWN, true, XIAOTAI_UI_CALL_VIDEO_SENDONLY));
    assert(companion_dial_action(dial, false, COMP_PRESENCE_UNKNOWN, true, XIAOTAI_UI_CALL_VIDEO_RECVONLY) == XIAOTAI_UI_VIDEO_DIAL);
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
