// SPDX-License-Identifier: MIT
#undef NDEBUG
#include "xiaotai/cloud.h"

#include <assert.h>
#include <stdbool.h>
#include <string.h>

static bool g_wrap_active;
static unsigned g_wrap_calls;
static xiaotai_err_t g_second_early_err;

xiaotai_err_t __real_xiaotai_cloud_service_selftest(const xiaotai_cloud_service_session *s,
                                                    const xiaotai_cloud_service_session_options *opts,
                                                    const xiaotai_cloud_service_profile_fields *f,
                                                    xiaotai_cloud_service_selftest_result *out);

xiaotai_err_t __wrap_xiaotai_cloud_service_selftest(const xiaotai_cloud_service_session *s,
                                                    const xiaotai_cloud_service_session_options *opts,
                                                    const xiaotai_cloud_service_profile_fields *f,
                                                    xiaotai_cloud_service_selftest_result *out)
{
    if (g_wrap_active && ++g_wrap_calls == 2U) {
        /* Simulate an early error return before writing *out. */
        return g_second_early_err;
    }
    return __real_xiaotai_cloud_service_selftest(s, opts, f, out);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static void poison_stack_frame(void)
{
    volatile unsigned char junk[256];
    for (size_t i = 0; i < sizeof junk; ++i) junk[i] = 0xA5U;
}

static void test_second_report_zero_initialized_on_early_error(void)
{
    const xiaotai_cloud_profile_t profile = {.version = "3.0.0-dev", .chip = "host", .board = "virtual"};
    const xiaotai_cloud_options_t device = {.override_base = "http://10.0.0.1:8080"};
    const xiaotai_cloud_options_t call = {.override_base = "http://call.test"};
    const xiaotai_cloud_report_t zero = {0};
    xiaotai_cloud_report_t r;

    /* Early non-FAIL error without touching &second must copy zeroed report, never stack garbage. */
    memset(&r, 0x5A, sizeof r);
    g_wrap_active = true;
    g_wrap_calls = 0U;
    g_second_early_err = XIAOTAI_ERR_NO_MEM;
    poison_stack_frame();
    assert(xiaotai_cloud_selftest(&device, &call, &profile, &r) == XIAOTAI_ERR_NO_MEM);
    g_wrap_active = false;
    assert(g_wrap_calls == 2U);
    assert(memcmp(&r, &zero, sizeof r) == 0);

    /* Early XIAOTAI_FAIL without touching &second must see second.demo_code == 0 and keep device stages. */
    memset(&r, 0x5A, sizeof r);
    g_wrap_active = true;
    g_wrap_calls = 0U;
    g_second_early_err = XIAOTAI_FAIL;
    poison_stack_frame();
    assert(xiaotai_cloud_selftest(&device, &call, &profile, &r) == XIAOTAI_FAIL);
    g_wrap_active = false;
    assert(g_wrap_calls == 2U);
    assert(r.demo_code == 482913U && r.profiled && !r.contacts && !r.devices && !r.wechat);
    assert(!r.faults_total && !r.faults_safe && r.requests == r.bind_reports + 2U);
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "item9") == 0) {
        test_second_report_zero_initialized_on_early_error();
        return 0;
    }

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

    test_second_report_zero_initialized_on_early_error();
    return 0;
}
