// SPDX-License-Identifier: MIT
#include "xiaotai/cloud.h"

#include <assert.h>
#include <string.h>

int main(void)
{
    xiaotai_cloud_profile_t profile = {.version = "3.0.0-dev", .chip = "host", .board = "virtual"};
    xiaotai_cloud_report_t r;
    assert(xiaotai_cloud_selftest(NULL, NULL, &profile, &r) == XIAOTAI_OK);
    assert(r.demo_code == 482913 && r.bind_reports == 2 && r.granted && r.logged_in && r.profiled);
    assert(r.contacts == 4 && r.devices == 2 && r.wechat == 2);
    assert(r.faults_total == 16 && r.faults_safe == 16 && r.requests == 21 && !r.refused);

    xiaotai_cloud_options_t device = {.override_base = "http://10.0.0.1:8080"};
    xiaotai_cloud_options_t call = {.override_base = "http://call.test"};
    assert(xiaotai_cloud_selftest(&device, &call, &profile, &r) == XIAOTAI_OK && r.faults_safe == 16);
    const xiaotai_cloud_options_t bad = {.override_base = "ftp://x"};
    assert(xiaotai_cloud_selftest(&bad, &call, &profile, &r) == XIAOTAI_FAIL);
    assert(!r.demo_code && !r.granted && !r.logged_in && !r.profiled && !r.contacts);
    assert(xiaotai_cloud_selftest(&device, &bad, &profile, &r) == XIAOTAI_FAIL);
    assert(r.profiled && !r.contacts && !r.faults_total);

    const xiaotai_cloud_options_t ipv6 = {.builtin_url = "HTTPS://[fe80::1%eth0]:443/path/services"};
    assert(xiaotai_cloud_selftest(&ipv6, NULL, &profile, &r) == XIAOTAI_OK);
    const char *invalid[] = {"http:///missing", "http://user@host", "http://host:0", "http://host:65536",
                             "http://host?query", "http://host/#fragment", "http://[::1", "http://host/ bad"};
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        xiaotai_cloud_options_t opts = ipv6;
        strcpy(opts.override_base, invalid[i]);
        assert(xiaotai_cloud_selftest(&opts, NULL, &profile, &r) == XIAOTAI_FAIL);
        assert(!r.granted && !r.requests);
    }
    strcpy(profile.version, "next");
    assert(xiaotai_cloud_selftest(NULL, NULL, &profile, &r) == XIAOTAI_FAIL);
    assert(r.logged_in && !r.profiled && !r.contacts);
    assert(xiaotai_cloud_selftest(NULL, NULL, NULL, &r) == XIAOTAI_ERR_INVALID_ARG && !r.logged_in);
    assert(xiaotai_cloud_selftest(NULL, NULL, &profile, NULL) == XIAOTAI_ERR_INVALID_ARG);
    return 0;
}
