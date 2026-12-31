// SPDX-License-Identifier: MIT
#include "xiaotai/cloud.h"

xiaotai_err_t xiaotai_cloud_selftest(const xiaotai_cloud_options_t *device,
                                     const xiaotai_cloud_options_t *call,
                                     const xiaotai_cloud_profile_t *profile,
                                     xiaotai_cloud_report_t *out)
{
    xiaotai_err_t err = xiaotai_cloud_service_selftest(NULL, device, profile, out);
    if (err != XIAOTAI_OK || !call) return err;

    /* One offline configuration supplies both endpoints. For a separate call
     * base, replay with that configuration and keep the device stages if the
     * service rejects it before binding. Never add two runs' counters. */
    xiaotai_cloud_report_t second = {.demo_code = 0};
    err = xiaotai_cloud_service_selftest(NULL, call, profile, &second);
    if (err == XIAOTAI_FAIL && !second.demo_code) {
        out->contacts = out->devices = out->wechat = 0;
        out->faults_safe = out->faults_total = 0;
        out->requests = out->bind_reports + 2U; /* login and profile */
    } else {
        *out = second;
    }
    return err;
}
