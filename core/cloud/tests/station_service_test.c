// SPDX-License-Identifier: MIT
#include "live_station.h"
#include "xiaotai/cloud_live.h"
#undef NDEBUG
#include <assert.h>

static bool active;
static unsigned scans, subscriptions;
bool xiaotai_framework_active(void) { return active; }
void live_local_station_changed(void) {}
xiaotai_err_t xiaotai_event_subscribe(const char *name, xiaotai_event_fn_t fn, void *ctx)
{
    assert(name && fn && !ctx);
    ++subscriptions;
    return XIAOTAI_OK;
}

static xiaotai_err_t profiles(xiaotai_ui_wifi_view_t *wifi, xiaotai_ui_network_view_t *link)
{
    assert(wifi);
    link->connected = true;
    link->rssi_dbm = -61;
    return XIAOTAI_OK;
}

static xiaotai_err_t row(uint64_t rev, uint16_t index, xiaotai_ui_wifi_row_t *out)
{
    assert(rev == 42 && index == 3 && out);
    return XIAOTAI_ERR_BUSY;
}

static xiaotai_err_t submit(uint64_t rev, uint32_t value, const xiaotai_ui_wifi_profile_t *p)
{
    if (!value) {
        assert(!rev && !p);
        ++scans;
    } else {
        assert(value == 5 && rev == 42 && p);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t retry(void) { return XIAOTAI_ERR_BUSY; }
static xiaotai_err_t other(void) { return XIAOTAI_FAIL; }

int main(void)
{
    const xiaotai_station_service_t service = {profiles, row, submit, retry};
    assert(xiaotai_live_station_bind(NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_station_service_t copy = service;
    copy.profiles = NULL;
    assert(xiaotai_live_station_bind(&copy) == XIAOTAI_ERR_INVALID_ARG);
    copy = service;
    copy.row = NULL;
    assert(xiaotai_live_station_bind(&copy) == XIAOTAI_ERR_INVALID_ARG);
    copy = service;
    copy.submit = NULL;
    assert(xiaotai_live_station_bind(&copy) == XIAOTAI_ERR_INVALID_ARG);
    copy = service;
    copy.retry = NULL;
    assert(xiaotai_live_station_bind(&copy) == XIAOTAI_ERR_INVALID_ARG);
    active = true;
    assert(xiaotai_live_station_bind(&service) == XIAOTAI_ERR_INVALID_STATE);
    active = false;
    copy = service;
    assert(!xiaotai_live_station_bind(&copy));
    copy.retry = other;
    assert(xiaotai_live_station_bind(&copy) == XIAOTAI_ERR_INVALID_STATE);
    live_station_start(&copy);
    xiaotai_live_system_hooks_t hooks = {0};
    live_station_install(&hooks);
    assert(!live_station_subscribe() && subscriptions == 3);
    live_station_t view = {0};
    assert(!hooks.station_read(&view) && view.link.signal_bars == 2);
    xiaotai_ui_wifi_row_t entry = {0};
    assert(hooks.station_row(42, 3, &entry) == XIAOTAI_ERR_BUSY);
    xiaotai_ui_request_t q = {.action = XIAOTAI_UI_NETWORK_RETRY};
    assert(hooks.station_submit(&q, NULL) == XIAOTAI_ERR_BUSY);
    q.action = XIAOTAI_UI_WIFI_SCAN;
    assert(!hooks.station_submit(&q, NULL) && scans == 1);
    q.action = XIAOTAI_UI_WIFI_PROFILE;
    assert(hooks.station_submit(&q, NULL) == XIAOTAI_ERR_INVALID_ARG);
    q.value = 5;
    q.generation = 42;
    xiaotai_ui_wifi_profile_t profile = {0};
    assert(!hooks.station_submit(&q, &profile));
    live_station_reset();
    live_station_start(&copy);
    assert(xiaotai_live_station_bind(&service) == XIAOTAI_ERR_INVALID_STATE);
    live_station_install(&hooks);
    q.action = XIAOTAI_UI_NETWORK_RETRY;
    assert(hooks.station_submit(&q, NULL) == XIAOTAI_FAIL);
    live_station_reset();
    live_station_start(NULL);
    assert(xiaotai_live_station_bind(&service) == XIAOTAI_ERR_INVALID_STATE);
    live_station_reset();
    assert(!xiaotai_live_station_bind(&service));
    return 0;
}
