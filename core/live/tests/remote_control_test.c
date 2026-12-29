// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#include "xiaotai/framework.h"
#include "xiaotai/resource_lease.h"
#include "xiaotai/live_business.h"
#include "xiaotai/live_provider.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <stdatomic.h>
#include <string.h>

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return NULL; }
static atomic_uint starts, stops, listeners, promotions;
static xiaotai_lease_key_t listener;
static bool ranked;
static uint64_t generation;
static xiaotai_signal_t synced;

xiaotai_err_t __real_xiaotai_lease_request(const xiaotai_lease_request_t *, xiaotai_lease_key_t *);
xiaotai_err_t __wrap_xiaotai_lease_request(const xiaotai_lease_request_t *req, xiaotai_lease_key_t *key)
{
    assert(req->resources == XIAOTAI_RESOURCE_LINK);
    if (!req->may_preempt) {
        assert(!strcmp(req->name, "standby"));
        assert(!__real_xiaotai_lease_request(req, key));
        listener = *key;
        ++listeners;
    } else {
        xiaotai_lease_snapshot_t snap;
        assert(!strcmp(req->name, "view") && req->generation == listener.generation);
        assert(!xiaotai_lease_snapshot(listener, &snap) && snap.held == XIAOTAI_RESOURCE_LINK);
        const xiaotai_err_t err = __real_xiaotai_lease_request(req, key);
        ++promotions;
        if (!ranked) {
            assert(err == XIAOTAI_ERR_BUSY);
            return err;
        }
        assert(!err && !xiaotai_lease_snapshot(*key, &snap) && snap.pending == XIAOTAI_RESOURCE_LINK);
    }
    return XIAOTAI_OK;
}

static xiaotai_video_mode_t preferred(void)
{
    assert(XIAOTAI_FEATURE_LIVE_VIEW);
    return XIAOTAI_VIDEO_OFF;
}

static xiaotai_err_t rtc_start(xiaotai_cloud_service_session *s, xiaotai_cloud_service_rtc_mode mode,
                               uint64_t gen)
{
    assert(s && gen && xiaotai_on_owner());
    if (mode == XIAOTAI_CLOUD_SERVICE_RTC_LISTEN) {
        assert(gen > generation);
        generation = gen;
        ++starts;
    } else {
        assert(mode == XIAOTAI_CLOUD_SERVICE_RTC_IDLE && gen == generation);
        ++stops;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t init(void)
{
    const xiaotai_live_config_t config = {.version = XIAOTAI_LIVE_CONFIG_VERSION, .size = sizeof config,
                                          .ring_timeout_ms = 300, .answer_timeout_ms = 300};
    return xiaotai_live_register(&config);
}

static void barrier(void *ctx) { xiaotai_signal_give(ctx); }
static void settle(void)
{
    for (int i = 0; i < 3; ++i) {
        assert(!xiaotai_run(barrier, &synced));
        assert(xiaotai_signal_take(&synced, 3000));
    }
}

static void exercise(bool with_priorities)
{
    ranked = with_priorities;
    generation = starts = stops = listeners = promotions = 0;
    assert(!xiaotai_signal_init(&synced));
    const xiaotai_live_cloud_ops_t ops = {.rtc_start = rtc_start};
    const xiaotai_live_media_ops_t media = {.get_preferred_video_mode = preferred};
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(void *)&generation, &ops);
    xiaotai_live_set_media(&media);
    /* Use the same view priority as the default cloud assembly. */
    static const xiaotai_priority_t activities[] = {{"view", 3}, {NULL, 0}};
    static const xiaotai_module_t module = {.name = "live", .init = init};
    static const xiaotai_module_t *const modules[] = {&module};
    const xiaotai_framework_config_t fw = {
        .modules = modules, .module_count = 1, .priorities = ranked ? activities : NULL,
    };
    assert(!xiaotai_framework_start(&fw));
    assert(!xiaotai_live_set_online(true, 1));
    settle();
    assert(!starts && !listeners && !promotions);
    const xiaotai_ui_binding_t bound = {.state = XIAOTAI_UI_BOUND, .delivery = XIAOTAI_UI_DELIVERY_CONFIRMED};
    assert(!xiaotai_live_set_binding(&bound));
    settle();
    /* Every established control link can close normally and immediately listen again. */
    for (unsigned round = 1; round <= 6; ++round) {
        assert(starts == round && listeners == round && promotions == round - 1 && !xiaotai_lease_idle());
        xiaotai_cloud_service_rtc_event ev = {.generation = generation, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY};
        assert(!xiaotai_live_feed_rtc_event(&ev));
        ev.state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED;
        assert(!xiaotai_live_feed_rtc_event(&ev));
        assert(!xiaotai_live_feed_rtc_event(&ev)); /* Duplicate CONNECTED cannot promote twice. */
        settle();
        xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
        assert(!xiaotai_ui_snapshot(&snap));
        assert(snap.view.state == XIAOTAI_UI_SESSION_IDLE && !snap.view_video);
        assert(starts == round && listeners == round && promotions == round);
        assert(stops == round - 1 && !xiaotai_lease_idle());
        if (!XIAOTAI_FEATURE_LIVE_VIEW) assert(!(snap.actions & (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN)));
        ev.state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED;
        assert(!xiaotai_live_feed_rtc_event(&ev));
        settle();
        assert(stops == round && starts == round + 1 && listeners == starts && !xiaotai_lease_idle());
    }
    /* A close before CONNECTED still backs off, even with an OK result. */
    xiaotai_cloud_service_rtc_event early = {.generation = generation, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED};
    assert(!xiaotai_live_feed_rtc_event(&early));
    settle();
    assert(stops == 7 && starts == 7 && xiaotai_lease_idle());
    assert(!xiaotai_live_set_online(false, 0));
    settle();
    xiaotai_live_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&synced);
}

int main(void)
{
    exercise(false);
    exercise(true);
    return 0;
}
