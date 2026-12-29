// SPDX-License-Identifier: MIT
#pragma once
/* Compatibility configuration for products without generated clock settings.
 * Platform builds can override each value independently. */
#ifndef XIAOTAI_LIVE_NTP_PRIMARY
#define XIAOTAI_LIVE_NTP_PRIMARY "ntp.aliyun.com"
#endif
#ifndef XIAOTAI_LIVE_NTP_SECONDARY
#define XIAOTAI_LIVE_NTP_SECONDARY "pool.ntp.org"
#endif
#ifndef XIAOTAI_LIVE_TIMEZONE
#define XIAOTAI_LIVE_TIMEZONE "CST-8"
#endif

#include "cloud_policy.h"
#include "xiaotai/port/clock.h"
#include <stdio.h>
#include <string.h>

static inline bool valid_time_servers(const xiaotai_network_defaults_t *net)
{
    if (!net->ntp_servers || !net->ntp_server_count || net->ntp_server_count > XIAOTAI_CLOCK_SERVERS_MAX)
        return false;
    for (size_t i = 0; i < net->ntp_server_count; ++i) {
        const char *host = net->ntp_servers[i];
        if (!host || !*host || strlen(host) >= XIAOTAI_CLOCK_NAME_MAX ||
            host[strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.:-")])
            return false;
    }
    return true;
}

static inline xiaotai_clock_config_t clock_defaults(char zone[XIAOTAI_CLOCK_NAME_MAX])
{
    static const char *const fallback[] = {XIAOTAI_LIVE_NTP_PRIMARY, XIAOTAI_LIVE_NTP_SECONDARY};
    const xiaotai_network_defaults_t *net = &g_xiaotai_product_policy.branding.network_defaults;
    xiaotai_clock_config_t cfg = {.servers = fallback, .server_count = 2, .timezone = XIAOTAI_LIVE_TIMEZONE};
    /* An explicitly empty list opts out of contacting any time server. */
    if (net->ntp_servers && !net->ntp_server_count) {
        cfg.servers = NULL;
        cfg.server_count = 0;
    } else if (valid_time_servers(net)) {
        cfg.servers = net->ntp_servers;
        cfg.server_count = net->ntp_server_count;
    }
    const int offset = net->timezone_offset_min;
    if (net->has_timezone_offset && offset >= -720 && offset <= 840) {
        /* POSIX TZ signs express minutes west of UTC. */
        const int minutes = offset < 0 ? -offset : offset;
        if (!offset) cfg.timezone = "UTC0";
        else {
            snprintf(zone, XIAOTAI_CLOCK_NAME_MAX, "UTC%c%d:%02d", offset > 0 ? '-' : '+',
                     minutes / 60, minutes % 60);
            cfg.timezone = zone;
        }
    }
    return cfg;
}
