// SPDX-License-Identifier: MIT
/* Included by the live owner harness. Keep the intent distinct from the view. */
#undef NDEBUG
#include <assert.h>

static struct {
    uint64_t last, active, retired;
    unsigned starts, cancels;
    xiaotai_err_t result;
} guidance;

static xiaotai_err_t record_guide(uint8_t action, uint64_t id, void *ctx)
{
    assert(ctx == &guidance && xiaotai_on_owner());
    bool free_lock = live_lock_try_acquire();
    assert(free_lock);
    live_lock_release();
    if (action == XIAOTAI_LIVE_GUIDE_CANCEL) {
        assert(id && id == guidance.active);
        guidance.retired = id;
        guidance.active = 0;
        ++guidance.cancels;
        return XIAOTAI_OK;
    }
    assert(action == XIAOTAI_LIVE_GUIDE_WECHAT_AUTHORIZATION && id > guidance.last && !guidance.active);
    guidance.last = id;
    ++guidance.starts;
    if (!guidance.result) guidance.active = id;
    return guidance.result;
}

static xiaotai_media_status_t guide_fence(uint64_t id)
{
    if (id != guidance.retired) return fm_cancel(id);
    assert(!guidance.active && xiaotai_on_owner() && !tone);
    guidance.retired = 0;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_err_t guide_system_action(void *ctx)
{
    assert(ctx == &guidance && !guidance.active && !guidance.retired);
    return XIAOTAI_OK;
}

static void guide_setup(bool screen)
{
    ai313_setup(screen);
    set_link(true);
    const xiaotai_live_system_hooks_t hooks = {
        .on_local_guide = record_guide, .ctx = &guidance,
        .reprovision = guide_system_action, .factory_reset = guide_system_action,
    };
    xiaotai_live_media_ops_t media = k_fake_media_ops;
    media.prompt_cancel = guide_fence;
    xiaotai_live_set_media(&media);
    xiaotai_live_set_system_hooks(&hooks);
    const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .generation = 1};
    xiaotai_err_t err = xiaotai_live_set_binding(&bound);
    assert(!err);
    err = xiaotai_live_set_book(NULL, 0, NULL);
    assert(!err);
    settle();
}

static void request_guide(void)
{
    const xiaotai_ui_request_t dial = dial_request(XIAOTAI_UI_WECHAT_AUDIO_DIAL, 0);
    xiaotai_err_t err = view_enqueue(&dial, xiaotai_ui_post);
    assert(!err);
    settle();
}

static void guide_revoke(void *ctx)
{
    (void)ctx;
    xiaotai_err_t rc = xiaotai_live_set_online(false, 0);
    assert(!rc);
    rc = xiaotai_live_set_binding_expiry(NULL, XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND);
    assert(!rc);
    rc = xiaotai_live_set_binding(&(xiaotai_ui_binding_t){.state = XIAOTAI_UI_UNBOUND});
    assert(!rc);
}

static void test_guide_exit(uint8_t action)
{
    guide_setup(false);
    request_guide();
    assert(guidance.active);
    const xiaotai_ui_request_t req = make_req(action, 0);
    xiaotai_err_t err = action ? view_enqueue(&req, xiaotai_ui_post) : xiaotai_run(guide_revoke, NULL);
    assert(!err);
    settle();
    assert(!guidance.active && !guidance.retired && guidance.starts == 1 && guidance.cancels == 1);
    xiaotai_live_reset();
    assert(guidance.cancels == 1);
}

static void test_local_guide(void)
{
    guide_setup(false);
    request_guide();
    assert(guidance.starts == 1 && guidance.active && !guidance.cancels);
    const uint64_t first = guidance.active;
    xiaotai_err_t err = xiaotai_live_set_resident(true);
    assert(!err);
    settle();
    assert(guidance.starts == 1 && guidance.active == first);
    request_guide();
    assert(guidance.starts == 2 && guidance.active > first && guidance.cancels == 1);
    assert(!g_cloud.last_dial_peer[0] && !g_ai313_wx_calls && !g_cloud.rtc_start_calls);

    ai313_start_active_ai();
    assert(!guidance.active && guidance.cancels == 2);
    const xiaotai_ui_request_t dial = dial_request(XIAOTAI_UI_WECHAT_AUDIO_DIAL, 0);
    err = xiaotai_ui_post(&dial);
    assert(err);
    settle();
    assert(guidance.starts == 2 && snap_now().ai.state == XIAOTAI_UI_SESSION_ACTIVE);

    guide_setup(false);
    guidance.result = XIAOTAI_ERR_BUSY;
    request_guide();
    guidance.result = XIAOTAI_ERR_NOT_ALLOWED;
    request_guide();
    guidance.result = XIAOTAI_OK;
    request_guide();
    assert(guidance.starts == 5 && guidance.cancels == 2 && guidance.active);
    const xiaotai_cloud_service_call_signal ring = {
        .online_generation = 1, .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "guide-ring", .caller_id = "caller"
    };
    err = xiaotai_live_feed_call_signal(&ring);
    assert(!err);
    settle();
    assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING && !guidance.active && guidance.cancels == 3);

    guide_setup(false);
    const xiaotai_ui_binding_t unbound = {.state = XIAOTAI_UI_UNBOUND, .generation = 2};
    err = xiaotai_live_set_binding(&unbound);
    assert(!err);
    request_guide();
    assert(guidance.starts == 5);
    guide_setup(false);
    const xiaotai_ui_request_t offline = dial_request(XIAOTAI_UI_WECHAT_AUDIO_DIAL, 0);
    set_link(false);
    (void)xiaotai_ui_post(&offline);
    settle();
    assert(guidance.starts == 5);
    guide_setup(false);
    const xiaotai_ui_request_t stale = dial_request(XIAOTAI_UI_WECHAT_AUDIO_DIAL, 0);
    const xiaotai_cloud_service_contact device = {
        .source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "device"
    };
    err = xiaotai_live_set_book(&device, 1, NULL);
    assert(!err);
    const uint64_t updated = snap_now().contacts_generation;
    assert(updated != stale.generation);
    (void)xiaotai_ui_post(&stale);
    settle();
    assert(guidance.starts == 5);
    guide_setup(true);
    request_guide();
    assert(guidance.starts == 5);
    guide_setup(false);
    const uint64_t ticket = live_contacts_begin(1);
    assert(ticket);
    request_guide();
    live_contacts_cancel();
    const xiaotai_cloud_service_contact_stats partial = {.dropped = 1};
    err = xiaotai_live_set_book(NULL, 0, &partial);
    assert(!err);
    request_guide();
    assert(guidance.starts == 5);
    guide_setup(false);
    request_guide();
    const uint64_t old = guidance.active;
    xiaotai_live_reset();
    assert(old && !guidance.active && guidance.cancels == 4);
    guide_setup(false);
    request_guide();
    assert(guidance.active > old);
    xiaotai_live_reset();
    assert(!guidance.active && guidance.cancels == 5);
}
