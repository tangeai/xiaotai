// SPDX-License-Identifier: MIT
/* The native station owns Wi-Fi profiles and DHCP. Feed address changes
 * through the regular network driver's token rather than emitting events
 * from a second, device-specific network owner. Main task only. */
#include "managed_station.h"
#include "managed_wifi.h"
#include "internal.h"
#include "station_gate.h"
#include "xiaotai/framework.h"
#include "xiaotai/net.h"
#include <errno.h>

static bool configured;
static bool running;
static uint64_t announced;

xiaotai_err_t xt_station_change_begin(void)
{
    if (xiaotai_restart_pending()) return XIAOTAI_ERR_INVALID_STATE;
    return net_gate_config_begin();
}

void xt_station_change_end(void)
{
    net_gate_config_end();
}

xiaotai_err_t xt_station_offline(void)
{
    if (configured) return XIAOTAI_ERR_INVALID_STATE;
    /* Only the in-process driver starts. No address is ever announced,
     * and offline assembly supplies neither a registration route nor a URL. */
    xiaotai_err_t rc = xt_managed_station_configure("02:00:00:00:00:01");
    if (!rc) configured = true;
    return rc;
}

xiaotai_err_t xt_station_open(const char *mac, const char *interface, const char *state, const char *run)
{
    if (configured || !mac || !interface || !state || !run)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t configured_rc = xt_managed_station_configure(mac);
    if (configured_rc) return configured_rc;
    configured = true;
    const XtWifiOptions wifi = {.interface = interface, .state_dir = state, .run_dir = run};
    int rc = xt_wifi_start(&wifi);
    if (rc) {
        xt_managed_station_detach();
        configured = false;
        switch (rc) {
        case -EALREADY: return XIAOTAI_ERR_INVALID_STATE;
        case -EAGAIN: return XIAOTAI_ERR_BUSY;
        case -EINVAL: return XIAOTAI_ERR_INVALID_ARG;
        case -ENOMEM: return XIAOTAI_ERR_NO_MEM;
        default: return XIAOTAI_FAIL;
        }
    }
    announced = 0;
    running = true;
    return XIAOTAI_OK;
}

void xt_station_tick(bool online, bool active)
{
    if (!running) return;
    XtNetworkSnapshot net;
    if (!xt_wifi_snapshot(&net)) {
        xt_managed_station_update(net.current_ssid, net.has_ip ? net.ipv4 : NULL);
        /* This bounded producer already runs at most five times per second.
         * Retry on the next tick if the owner queue was full. */
        if (announced != net.generation &&
            !xiaotai_event_emit(XIAOTAI_EVENT_NET_PROFILES, NULL, NULL, 0))
            announced = net.generation;
    }
    xt_wifi_set_link_policy((online ? XT_WIFI_PATH_CONFIRMED : 0u) | (active ? XT_WIFI_HOLD_LINK : 0u));
}

void xt_station_close(void)
{
    if (running) xt_wifi_stop();
    running = false;
    if (configured) {
        xt_managed_station_detach();
        /* The last LOST message is asynchronous. Drain the engine while
         * the process still owns its drivers, clock and random source. */
        xiaotai_net_reset();
    }
    configured = false;
}
