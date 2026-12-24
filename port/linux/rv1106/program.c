// SPDX-License-Identifier: MIT
#include "boot.h"
#include "xt_linux.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/entry.h"
#include "xiaotai/port/local.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

/* The original Linux product registered the interface hardware address
 * when commissioning this board. Fetch it at RTC start, independently of
 * the HTTP login fields, temporary binding and MQTT credentials. */
static int read_registration(const void *source, char *id, size_t capacity)
{
    if (!source || !id || capacity<18) return -EINVAL;
    return xt_linux_mac(source,id);
}

static int launch(const xt_boot_t *o, xiaotai_entry_fn *run,
                  const xiaotai_entry_module_t *const *modules, size_t count)
{
    if (!o->offline && xt_linux_attach()) {
        fputs("hardware adapter unavailable on this system\n", stderr);
        return 78;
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
        .state_dir = o->state, .run_dir = o->run, .interface_name = o->interface,
        .fingerprint = mac, .offline = o->offline, .probe = o->self_test || o->check,
        .recover = o->recover, .quit = xt_linux_quit, .listen = xt_local_listen,
        .disconnect = xt_local_stop,
        .registration = {.context=o->interface,
            .read=o->offline || o->recover || o->check ? NULL : read_registration}
    };
    int status = run(&options, modules, count);
    if (!status && options.probe) puts("framework, storage and offline workers ready");
    return status;
}

int xiaotai_port_launch(int argc, char **argv, xiaotai_entry_fn *run,
                        const xiaotai_entry_module_t *const *modules, size_t count)
{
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
            status = launch(&options, run, modules, count);
            if (exclusive) xt_local_close();
        }
    }
    return xt_boot_finish(&options, status);
}
