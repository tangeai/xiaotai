// SPDX-License-Identifier: MIT
/* Local authorization and presentation stay on the business owner. */
#include "live_station.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"

static xiaotai_err_t submit(const xiaotai_ui_request_t *q, const xiaotai_ui_wifi_profile_t *p)
{
    switch (q->action) {
    case XIAOTAI_UI_NETWORK_RETRY:
        return xiaotai_net_live_retry();
    case XIAOTAI_UI_WIFI_SCAN:
        return xiaotai_net_live_profile_submit(0, 0, NULL);
    case XIAOTAI_UI_WIFI_PROFILE:
        if (!q->value) return XIAOTAI_ERR_INVALID_ARG;
        return xiaotai_net_live_profile_submit(q->generation, q->value, p);
    default:
        return XIAOTAI_ERR_INVALID_ARG;
    }
}

static xiaotai_err_t station_read(live_station_t *out)
{
    xiaotai_err_t err = xiaotai_net_live_profiles(&out->wifi, &out->link);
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
    hooks->station_row = xiaotai_net_live_profile_row;
    hooks->station_submit = submit;
}

xiaotai_err_t live_station_subscribe(void)
{
    xiaotai_err_t err = xiaotai_event_subscribe("net.profiles", changed, NULL);
    if (!err) err = xiaotai_event_subscribe("net.state", changed, NULL);
    if (!err) err = xiaotai_event_subscribe("net.signal", changed, NULL);
    return err;
}
