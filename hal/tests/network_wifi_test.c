// SPDX-License-Identifier: MIT
/* Host ASan+UBSan+LSan tests for portable L5 network_wifi adapter
 * (hal/adapters/network_wifi.c) over unified L7 XIAOTAI_CHIP_KV_RO. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai_kv_host.h"
#include "xiaotai/drivers/network_wifi.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/kv_ro.h"

extern void xiaotai_network_wifi_test_set_query(xiaotai_chip_query_t fn);
extern void xiaotai_network_wifi_test_destroy(const xiaotai_network_t *network);

static bool all_zero(const char *buf, size_t len)
{
    for (size_t i = 0U; i < len; ++i) {
        if (buf[i] != '\0') return false;
    }
    return true;
}

typedef struct {
    char lines[4][160];
    size_t count;
} report_capture_t;

static void capture_line(void *ctx, const char *line)
{
    report_capture_t *cap = (report_capture_t *)ctx;
    if (cap->count < 4U) {
        snprintf(cap->lines[cap->count++], sizeof(cap->lines[0]), "%s", line);
    }
}

/* --------------------------------------------------- mock KV_RO capability */

typedef enum {
    MOCK_MODE_PASS_BOTH = 0,
    MOCK_MODE_FAIL_SECOND_PARTIAL,
    MOCK_MODE_NO_NUL_FIRST,
    MOCK_MODE_NO_NUL_SECOND,
} mock_kv_mode_t;

static mock_kv_mode_t s_mock_mode;
static uint32_t s_mock_calls;
static xiaotai_err_t s_mock_second_err = XIAOTAI_FAIL;

static xiaotai_err_t mock_get_str(const char *partition, const char *space, const char *key,
                                  char *out, size_t capacity, uint32_t timeout_ms)
{
    (void)partition;
    (void)space;
    assert(timeout_ms > 0U);
    ++s_mock_calls;
    const bool is_ssid = (strcmp(key, "ssid") == 0);
    if (is_ssid) {
        if (s_mock_mode == MOCK_MODE_NO_NUL_FIRST) {
            memset(out, 'S', capacity);
            return XIAOTAI_OK;
        }
        snprintf(out, capacity, "%s", "SecretSSID");
        return XIAOTAI_OK;
    }
    if (s_mock_mode == MOCK_MODE_FAIL_SECOND_PARTIAL) {
        /* Simulate buggy backend writing partial password before failing */
        if (capacity >= 4U) memcpy(out, "Part", 4U);
        return s_mock_second_err;
    }
    if (s_mock_mode == MOCK_MODE_NO_NUL_SECOND) {
        memset(out, 'P', capacity);
        return XIAOTAI_OK;
    }
    snprintf(out, capacity, "%s", "SecretPass123");
    return XIAOTAI_OK;
}

static xiaotai_kv_ro_ops_t s_mock_kv_ops = {
    .get_str = mock_get_str,
};

static xiaotai_chip_cap_t s_mock_kv_cap;
static bool s_mock_kv_null;

static const xiaotai_chip_cap_t *mock_kv_query(uint32_t id)
{
    if (id != XIAOTAI_CHIP_KV_RO || s_mock_kv_null) return NULL;
    return &s_mock_kv_cap;
}

static void reset_mock_kv(void)
{
    s_mock_kv_null = false;
    s_mock_mode = MOCK_MODE_PASS_BOTH;
    s_mock_calls = 0U;
    s_mock_second_err = XIAOTAI_FAIL;
    s_mock_kv_ops.get_str = mock_get_str;
    s_mock_kv_cap = (xiaotai_chip_cap_t){
        .struct_size = sizeof(xiaotai_chip_cap_t),
        .id = XIAOTAI_CHIP_KV_RO,
        .major = 1U,
        .minor = 0U,
        .patch = 0U,
        .features = 0U,
        .limit = 128U,
        .ops_size = sizeof(xiaotai_kv_ro_ops_t),
        .ops = &s_mock_kv_ops,
    };
}

/* -------------------------------------------------------------- test cases */

static void test_invalid_args_and_no_capability_rejection(void)
{
    xiaotai_network_wifi_test_set_query(NULL);
    const xiaotai_network_t *net = (const xiaotai_network_t *)(uintptr_t)0x1;
    const xiaotai_network_wifi_config_t base = {
        .provisioning = XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL,
    };

    assert(xiaotai_network_wifi_create(NULL, &net) == XIAOTAI_ERR_INVALID_ARG && net == NULL);
    assert(xiaotai_network_wifi_create(&base, NULL) == XIAOTAI_ERR_INVALID_ARG);

    /* Incomplete or empty store tuples are rejected with INVALID_ARG */
    const xiaotai_network_wifi_config_t bad_cfgs[] = {
        {.provisioning = XIAOTAI_PROVISION_PORTAL, .store = "", .space = "s", .ssid_key = "k1", .password_key = "k2"},
        {.provisioning = XIAOTAI_PROVISION_PORTAL, .store = "p", .space = NULL, .ssid_key = "k1", .password_key = "k2"},
        {.provisioning = XIAOTAI_PROVISION_PORTAL, .store = "p", .space = "", .ssid_key = "k1", .password_key = "k2"},
        {.provisioning = XIAOTAI_PROVISION_PORTAL, .store = "p", .space = "s", .ssid_key = NULL, .password_key = "k2"},
        {.provisioning = XIAOTAI_PROVISION_PORTAL, .store = "p", .space = "s", .ssid_key = "", .password_key = "k2"},
        {.provisioning = XIAOTAI_PROVISION_PORTAL, .store = "p", .space = "s", .ssid_key = "k1", .password_key = NULL},
        {.provisioning = XIAOTAI_PROVISION_PORTAL, .store = "p", .space = "s", .ssid_key = "k1", .password_key = ""},
    };
    for (size_t i = 0U; i < sizeof(bad_cfgs) / sizeof(bad_cfgs[0]); ++i) {
        net = (const xiaotai_network_t *)(uintptr_t)0x1;
        assert(xiaotai_network_wifi_create(&bad_cfgs[i], &net) == XIAOTAI_ERR_INVALID_ARG && net == NULL);
    }

    /* KV_RO == NULL (e.g. BK7258): store==NULL succeeds, store!=NULL rejected with NOT_SUPPORTED */
    reset_mock_kv();
    s_mock_kv_null = true;
    xiaotai_network_wifi_test_set_query(mock_kv_query);

    assert(xiaotai_network_wifi_create(&base, &net) == XIAOTAI_OK && net != NULL);
    assert(net->desc.kind == XIAOTAI_NETWORK_WIFI);
    assert(net->desc.provisioning == base.provisioning);
    assert(net->launcher_network == NULL);
    report_capture_t cap = {0};
    xiaotai_network_wifi_report(net, capture_line, &cap);
    assert(cap.count == 1U && strstr(cap.lines[0], "no launcher") != NULL);
    xiaotai_network_wifi_test_destroy(net);
    net = NULL;

    const xiaotai_network_wifi_config_t with_store = {
        .provisioning = XIAOTAI_PROVISION_PORTAL,
        .store = "sysmeta",
        .space = "wifi",
        .ssid_key = "ssid",
        .password_key = "pass",
    };
    assert(xiaotai_network_wifi_create(&with_store, &net) == XIAOTAI_ERR_NOT_SUPPORTED && net == NULL);

    /* Malformed KV_RO capability table also rejected with NOT_SUPPORTED */
    reset_mock_kv();
    s_mock_kv_cap.major = 2U;
    assert(xiaotai_network_wifi_create(&with_store, &net) == XIAOTAI_ERR_NOT_SUPPORTED && net == NULL);

    reset_mock_kv();
    s_mock_kv_cap.ops_size = sizeof(xiaotai_kv_ro_ops_t) - 1U;
    assert(xiaotai_network_wifi_create(&with_store, &net) == XIAOTAI_ERR_NOT_SUPPORTED && net == NULL);

    reset_mock_kv();
    s_mock_kv_ops.get_str = NULL;
    assert(xiaotai_network_wifi_create(&with_store, &net) == XIAOTAI_ERR_NOT_SUPPORTED && net == NULL);

    xiaotai_network_wifi_report(NULL, capture_line, &cap);
    xiaotai_network_wifi_test_set_query(NULL);
}

static void test_host_kv_ro_success_zeroing_and_recovery(void)
{
    xiaotai_network_wifi_test_set_query(NULL);
    xiaotai_kv_ro_host_clear();

    const xiaotai_network_wifi_config_t cfg = {
        .provisioning = XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_BLE,
        .store = "sysmeta",
        .space = "wifi",
        .ssid_key = "ssid",
        .password_key = "pass",
    };
    const xiaotai_network_t *net = NULL;
    assert(xiaotai_network_wifi_create(&cfg, &net) == XIAOTAI_OK && net != NULL);
    assert(net->launcher_network != NULL);

    char ssid[33];
    char pass[65];

    /* Invalid args to launcher_network */
    assert(net->launcher_network(net->self, NULL, sizeof(ssid), pass, sizeof(pass)) == XIAOTAI_ERR_INVALID_ARG);
    assert(net->launcher_network(net->self, ssid, 0U, pass, sizeof(pass)) == XIAOTAI_ERR_INVALID_ARG);
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), NULL, sizeof(pass)) == XIAOTAI_ERR_INVALID_ARG);
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), pass, 0U) == XIAOTAI_ERR_INVALID_ARG);

    /* Case 1: Both keys missing -> NOT_FOUND and both buffers completely zeroed */
    memset(ssid, 0xA5, sizeof(ssid));
    memset(pass, 0x5A, sizeof(pass));
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), pass, sizeof(pass)) == XIAOTAI_ERR_NOT_FOUND);
    assert(all_zero(ssid, sizeof(ssid)));
    assert(all_zero(pass, sizeof(pass)));

    /* Case 2: SSID present (1st read succeeds!), password missing -> MUST zero BOTH buffers! */
    assert(xiaotai_kv_ro_host_set_str("sysmeta", "wifi", "ssid", "TopSecretNet") == XIAOTAI_OK);
    memset(ssid, 0xA5, sizeof(ssid));
    memset(pass, 0x5A, sizeof(pass));
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), pass, sizeof(pass)) == XIAOTAI_ERR_NOT_FOUND);
    assert(all_zero(ssid, sizeof(ssid)));
    assert(all_zero(pass, sizeof(pass)));

    /* Case 3: Password exists but exceeds caller buffer capacity -> INVALID_SIZE and zero BOTH */
    assert(xiaotai_kv_ro_host_set_str("sysmeta", "wifi", "pass", "VeryLongSecretPassword") == XIAOTAI_OK);
    char small_pass[8];
    memset(ssid, 0xA5, sizeof(ssid));
    memset(small_pass, 0x5A, sizeof(small_pass));
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), small_pass, sizeof(small_pass)) ==
           XIAOTAI_ERR_INVALID_SIZE);
    assert(all_zero(ssid, sizeof(ssid)));
    assert(all_zero(small_pass, sizeof(small_pass)));

    /* Case 4: Backend transient failure -> zero BOTH */
    xiaotai_kv_ro_host_fail(XIAOTAI_ERR_TIMEOUT);
    memset(ssid, 0xA5, sizeof(ssid));
    memset(pass, 0x5A, sizeof(pass));
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), pass, sizeof(pass)) == XIAOTAI_ERR_TIMEOUT);
    assert(all_zero(ssid, sizeof(ssid)));
    assert(all_zero(pass, sizeof(pass)));
    xiaotai_kv_ro_host_fail(XIAOTAI_OK);

    /* Case 5: Normal read succeeds and report never leaks credentials */
    memset(ssid, 0xA5, sizeof(ssid));
    memset(pass, 0x5A, sizeof(pass));
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), pass, sizeof(pass)) == XIAOTAI_OK);
    assert(strcmp(ssid, "TopSecretNet") == 0);
    assert(strcmp(pass, "VeryLongSecretPassword") == 0);

    report_capture_t cap = {0};
    xiaotai_network_wifi_report(net, capture_line, &cap);
    assert(cap.count == 1U);
    assert(strstr(cap.lines[0], "launcher store sysmeta: 5 reads, last 0x0") != NULL);
    assert(strstr(cap.lines[0], "TopSecretNet") == NULL);
    assert(strstr(cap.lines[0], "VeryLongSecretPassword") == NULL);

    /* Case 6: Open network (empty password "") succeeds cleanly */
    assert(xiaotai_kv_ro_host_set_str("sysmeta", "wifi", "pass", "") == XIAOTAI_OK);
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), pass, sizeof(pass)) == XIAOTAI_OK);
    assert(strcmp(ssid, "TopSecretNet") == 0 && strcmp(pass, "") == 0);

    xiaotai_network_wifi_test_destroy(net);
    xiaotai_kv_ro_host_clear();
}

static void test_mock_partial_and_unterminated_zeroing(void)
{
    reset_mock_kv();
    xiaotai_network_wifi_test_set_query(mock_kv_query);

    const xiaotai_network_wifi_config_t cfg = {
        .provisioning = XIAOTAI_PROVISION_PORTAL,
        .store = "sysmeta",
        .space = "wifi",
        .ssid_key = "ssid",
        .password_key = "pass",
    };
    const xiaotai_network_t *net = NULL;
    assert(xiaotai_network_wifi_create(&cfg, &net) == XIAOTAI_OK && net != NULL);

    char ssid[32];
    char pass[32];

    /* Partial write on 2nd read + failure -> BOTH wiped completely */
    s_mock_mode = MOCK_MODE_FAIL_SECOND_PARTIAL;
    s_mock_second_err = XIAOTAI_FAIL;
    memset(ssid, 0xEE, sizeof(ssid));
    memset(pass, 0xEE, sizeof(pass));
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), pass, sizeof(pass)) == XIAOTAI_FAIL);
    assert(all_zero(ssid, sizeof(ssid)));
    assert(all_zero(pass, sizeof(pass)));

    /* Unterminated 1st read -> INVALID_SIZE + BOTH wiped */
    s_mock_mode = MOCK_MODE_NO_NUL_FIRST;
    memset(ssid, 0xEE, sizeof(ssid));
    memset(pass, 0xEE, sizeof(pass));
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), pass, sizeof(pass)) == XIAOTAI_ERR_INVALID_SIZE);
    assert(all_zero(ssid, sizeof(ssid)));
    assert(all_zero(pass, sizeof(pass)));

    /* Unterminated 2nd read -> INVALID_SIZE + BOTH wiped */
    s_mock_mode = MOCK_MODE_NO_NUL_SECOND;
    memset(ssid, 0xEE, sizeof(ssid));
    memset(pass, 0xEE, sizeof(pass));
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), pass, sizeof(pass)) == XIAOTAI_ERR_INVALID_SIZE);
    assert(all_zero(ssid, sizeof(ssid)));
    assert(all_zero(pass, sizeof(pass)));

    /* Recovery to normal read */
    s_mock_mode = MOCK_MODE_PASS_BOTH;
    assert(net->launcher_network(net->self, ssid, sizeof(ssid), pass, sizeof(pass)) == XIAOTAI_OK);
    assert(strcmp(ssid, "SecretSSID") == 0 && strcmp(pass, "SecretPass123") == 0);

    xiaotai_network_wifi_test_destroy(net);
    xiaotai_network_wifi_test_set_query(NULL);
}

int main(void)
{
    test_invalid_args_and_no_capability_rejection();
    test_host_kv_ro_success_zeroing_and_recovery();
    test_mock_partial_and_unterminated_zeroing();
    printf("PASS hal_network_wifi\n");
    return 0;
}
