// SPDX-License-Identifier: MIT
/* The business API's loopback self-test as the desk's front ends see it
 * (xiaotai/desk_ui_contract.h): plain strings in, the stages reached out. */
#include "xiaotai/desk_ui_contract.h"

#include <string.h>

#include "xiaotai/cloud.h"

/* Never run a diagnostic against a truncated address or profile. Empty
 * required fields let the service report the corresponding failed stage. */
static void diagnostic_field(char *dst, size_t cap, const char *value)
{
    if (value && strlen(value) < cap) strcpy(dst, value);
}

xiaotai_err_t xiaotai_desk_ui_api_selftest(const xiaotai_desk_ui_api_config_t *config,
                                           xiaotai_desk_ui_api_report_t *out)
{
    if (!config || !out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_cloud_options_t device = {.override_base = ""}, call = {.override_base = ""};
    xiaotai_cloud_profile_t profile = {.version = ""};
    diagnostic_field(device.override_base, sizeof device.override_base, config->device_base);
    diagnostic_field(call.override_base, sizeof call.override_base, config->call_base);
    diagnostic_field(profile.version, sizeof profile.version, config->version);
    diagnostic_field(profile.chip, sizeof profile.chip, config->chip);
    diagnostic_field(profile.board, sizeof profile.board, config->board);
    xiaotai_cloud_report_t r = {.demo_code = 0};
    const xiaotai_err_t err = xiaotai_cloud_selftest(config->device_base ? &device : NULL,
                                                     config->call_base ? &call : NULL, &profile, &r);
    *out = (xiaotai_desk_ui_api_report_t){
        .demo_code = r.demo_code, .bind_reports = r.bind_reports,
        .granted = r.granted, .logged_in = r.logged_in, .profiled = r.profiled,
        .contacts = r.contacts, .devices = r.devices, .wechat = r.wechat,
        .faults_safe = r.faults_safe, .faults_total = r.faults_total,
        .requests = r.requests, .refused = r.refused,
    };
    return err;
}
