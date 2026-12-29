// SPDX-License-Identifier: MIT
#include "launch.h"
#include "xiaotai/app_start.h"
#include "xiaotai_product_config.h"
#include "foreground.h"
#include "station_gate.h"

static int start(const xiaotai_entry_options_t *o)
{
    if (o->recover) return o->restore ? o->restore() : 75;
    if (!o->offline && !o->probe) {
        if (!o->restore || o->restore()) return 75;
        if (xt_station_open(o->fingerprint, o->station, o->state_dir, o->run_dir)) return 75;
    } else if (xt_station_offline()) {
        return 75;
    }
    const xt_foreground_t ui = {
        .interactive = !o->probe && !o->offline, .quit = o->quit,
        .listen = o->listen, .disconnect = o->disconnect, .station_tick = xt_station_tick,
    };
    const char *url = XIAOTAI_PRODUCT_DISCOVERY_URL;
#ifdef XIAOTAI_DISCOVERY_URL
    if (XIAOTAI_DISCOVERY_URL[0] != '\0') url = XIAOTAI_DISCOVERY_URL;
#endif
    const xiaotai_app_process_t hooks = {
        .url = url,
        .offline = o->offline, .probe = o->probe, .portrait = o->portrait,
        .foreground = xt_live_foreground, .context = &ui, .station_close = xt_station_close,
    };
    return xiaotai_app_run_process(&hooks);
}

int main(int argc, char **argv)
{
    return xiaotai_port_launch(argc, argv, start);
}
