// SPDX-License-Identifier: MIT
/* Local authorization and presentation stay on the business owner. */
#include "live_station.h"
#include "xiaotai/framework.h"

static xiaotai_station_service_t station;
static bool sealed;

xiaotai_err_t xiaotai_live_station_bind(const xiaotai_station_service_t *service)
{
    if (!live_station_valid(service))
        return XIAOTAI_ERR_INVALID_ARG;
    if (sealed || station.profiles || xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    station = *service;
    return XIAOTAI_OK;
}

bool live_station_bound(void) { return station.profiles != NULL; }

/* Seal the choice before boot callbacks, even if startup later fails. */
void live_station_start(const xiaotai_station_service_t *defaults)
{
    if (!station.profiles && defaults) station = *defaults;
    sealed = true;
}

void live_station_reset(void)
{
    sealed = false;
    station = (xiaotai_station_service_t){.profiles = NULL};
}

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
static xiaotai_err_t submit(const xiaotai_ui_request_t *q, const xiaotai_ui_wifi_profile_t *p)
{
    switch (q->action) {
    case XIAOTAI_UI_NETWORK_RETRY:
        return station.retry();
    case XIAOTAI_UI_WIFI_SCAN:
        return station.submit(0, 0, NULL);
    case XIAOTAI_UI_WIFI_PROFILE:
        if (!q->value) return XIAOTAI_ERR_INVALID_ARG;
        return station.submit(q->generation, q->value, p);
    default:
        return XIAOTAI_ERR_INVALID_ARG;
    }
}

static xiaotai_err_t station_read(live_station_t *out)
{
    xiaotai_err_t err = station.profiles(&out->wifi, &out->link);
    if (err) return err;
    int16_t dbm = out->link.rssi_dbm;
    if (!out->link.connected)
        out->link.signal_bars = XIAOTAI_UI_SIGNAL_DISCONNECTED;
    else if (dbm)
        out->link.signal_bars = dbm >= -60 ? 3 : dbm >= -75 ? 2 : 1;
    return XIAOTAI_OK;
}

static void changed(const xiaotai_event_t *event, void *context)
{
    (void)event;
    (void)context;
    live_local_station_changed();
}

void live_station_install(xiaotai_live_system_hooks_t *hooks)
{
    hooks->station_read = station_read;
    hooks->station_row = station.row;
    hooks->station_submit = submit;
}

xiaotai_err_t live_station_subscribe(void)
{
    xiaotai_err_t err = xiaotai_event_subscribe("net.profiles", changed, NULL);
    if (!err) err = xiaotai_event_subscribe("net.state", changed, NULL);
    if (!err) err = xiaotai_event_subscribe("net.signal", changed, NULL);
    return err;
}
#endif
