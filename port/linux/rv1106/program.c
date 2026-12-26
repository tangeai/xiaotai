// SPDX-License-Identifier: MIT
#include "boot.h"
#include "panel_driver.h"
#include "av_driver.h"
#include "xt_linux.h"
#include "xiaotai/port/clock.h"
#include "../launch.h"
#include "../local.h"
#include <stdio.h>
#include <stdlib.h>

static int restore(void)
{
    return xt_port_av()->recover() ? 75 : 0;
}

static int launch(const xt_boot_t *o, xiaotai_entry_fn *run)
{
    if (!o->offline && xt_linux_attach()) {
        fputs("hardware adapter unavailable on this system\n", stderr);
        return 78;
    }
    int portrait = 0;
    if (!o->offline && !o->recover && !o->self_test) {
        /* The installer runs the same orientation check as normal startup. */
        portrait = xt_port_av()->video_portrait();
        if (portrait < 0) {
            fputs("invalid video encoder rotation\n", stderr);
            return 78;
        }
    }
    char mac[18] = {0};
    if (!o->recover) {
        if (!o->offline && (xt_linux_config_validate(o->ca,getenv("LUCKFOX_VQE_CONFIG")) ||
                            xt_linux_mac(o->interface,mac))) {
            fputs("configuration or interface address invalid\n", stderr);
            return 78;
        }
        const char *server = "system";
        xiaotai_clock_config_t clock = {
            .servers = &server, .server_count = 1, .timezone = "CST-8", .trust_kept_time = true
        };
        if (xiaotai_clock_init(&clock)) return 78;
    }
    const xiaotai_entry_options_t options = {
        .station = o->interface, .state_dir = o->state, .run_dir = o->run,
        .fingerprint = mac, .offline = o->offline, .probe = o->self_test || o->check,
        .restore = restore, .portrait = portrait == 1,
        .recover = o->recover, .quit = xt_linux_quit, .listen = xt_local_listen,
        .disconnect = xt_local_stop,
    };
    int status = run(&options);
    xt_panel_touch_close();
    if (!status && options.probe) puts("framework, storage and offline workers ready");
    return status;
}

int xiaotai_port_launch(int argc, char **argv, xiaotai_entry_fn *run)
{
    if (!run) return 78;
    xt_boot_t options = {0};
    int status = xt_boot_options(argc, argv, &options);
    if (status < 0) {
        /* Recovery and config probes also load the vendor adapter.
         * Acquire the control lock before either can touch the device. */
        bool exclusive = !options.self_test;
        if (exclusive && xt_local_reserve(options.run)) {
            fputs("another instance or invalid control directory\n", stderr);
            status = 75;
        } else {
            status = launch(&options, run);
            if (exclusive) xt_local_close();
        }
    }
    return xt_boot_finish(&options, status);
}
