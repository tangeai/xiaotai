// SPDX-License-Identifier: MIT
/* Host replay tests for the ESP32-P4 -> ESP32-C6 3.0.7 factory updater FSM. */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "upgrade_fsm.h"

typedef struct {
    int ota0_valid_rc;
    int ota0_second_check_rc;
    int ota0_checks;
    char ota0_project[32];
    char ota0_version[32];

    int transport_rc;
    bool unversioned_c6;
    bool has_init_tlv_ver;
    uint32_t init_tlv_ver;
    int rpc_rc;
    uint32_t rpc_ver;
    int rpc_succeed_on_attempt;

    int ota_begin_rc;
    int ota_write_fail_at_call;
    int ota_end_rc;
    int ota_activate_rc;
    int set_boot_rc;

    int init_calls;
    int rpc_calls;
    int begin_calls;
    int write_calls;
    int end_calls;
    int activate_calls;
    int set_boot_calls;
    int restart_calls;
    int progress_calls;
    uint32_t total_delay_ms;

    uint8_t *written_buf;
    size_t written_cap;
    size_t written_len;
} mock_env_t;

static void mock_init(mock_env_t *m, size_t cap)
{
    memset(m, 0, sizeof(*m));
    strncpy(m->ota0_project, XT_PRODUCT_PROJECT_NAME, sizeof(m->ota0_project) - 1);
    strncpy(m->ota0_version, "3.0.0-test", sizeof(m->ota0_version) - 1);
    m->rpc_rc = -1;
    m->ota_write_fail_at_call = -1;
    if (cap > 0) {
        m->written_buf = calloc(1, cap);
        assert(m->written_buf != NULL);
        m->written_cap = cap;
    }
}

static void mock_destroy(mock_env_t *m)
{
    free(m->written_buf);
    m->written_buf = NULL;
}

static int mock_validate_ota0(void *ctx, char project[32], char version[32])
{
    mock_env_t *m = ctx;
    ++m->ota0_checks;
    int rc = (m->ota0_checks >= 2 && m->ota0_second_check_rc != 0)
        ? m->ota0_second_check_rc
        : m->ota0_valid_rc;
    if (rc != 0)
        return rc;
    memcpy(project, m->ota0_project, 32);
    memcpy(version, m->ota0_version, 32);
    return 0;
}

static int mock_init_transport(void *ctx)
{
    mock_env_t *m = ctx;
    ++m->init_calls;
    return m->transport_rc;
}

static bool mock_is_unversioned_c6(void *ctx)
{
    mock_env_t *m = ctx;
    return m->unversioned_c6;
}

static bool mock_get_init_fw_version(void *ctx, uint32_t *ver_out)
{
    mock_env_t *m = ctx;
    if (!m->has_init_tlv_ver)
        return false;
    *ver_out = m->init_tlv_ver;
    return true;
}

static int mock_get_rpc_fw_version(void *ctx, uint32_t *ver_out)
{
    mock_env_t *m = ctx;
    ++m->rpc_calls;
    if (m->rpc_succeed_on_attempt > 0 && m->rpc_calls >= m->rpc_succeed_on_attempt) {
        *ver_out = m->rpc_ver;
        return 0;
    }
    if (m->rpc_rc == 0) {
        *ver_out = m->rpc_ver;
        return 0;
    }
    return -1;
}

static int mock_ota_begin(void *ctx)
{
    mock_env_t *m = ctx;
    ++m->begin_calls;
    return m->ota_begin_rc;
}

static int mock_ota_write(void *ctx, const uint8_t *chunk, size_t len)
{
    mock_env_t *m = ctx;
    ++m->write_calls;
    if (m->ota_write_fail_at_call == m->write_calls)
        return -1;
    assert(m->written_len + len <= m->written_cap);
    memcpy(m->written_buf + m->written_len, chunk, len);
    m->written_len += len;
    return 0;
}

static int mock_ota_end(void *ctx)
{
    mock_env_t *m = ctx;
    ++m->end_calls;
    return m->ota_end_rc;
}

static int mock_ota_activate(void *ctx)
{
    mock_env_t *m = ctx;
    ++m->activate_calls;
    return m->ota_activate_rc;
}

static void mock_delay_ms(void *ctx, uint32_t ms)
{
    mock_env_t *m = ctx;
    m->total_delay_ms += ms;
}

static int mock_set_boot_ota0(void *ctx)
{
    mock_env_t *m = ctx;
    ++m->set_boot_calls;
    return m->set_boot_rc;
}

static void mock_restart(void *ctx)
{
    mock_env_t *m = ctx;
    ++m->restart_calls;
}

static void mock_log_progress(void *ctx, size_t written, size_t total)
{
    mock_env_t *m = ctx;
    (void)written;
    (void)total;
    ++m->progress_calls;
}

static const xt_c6_updater_ops_t MOCK_OPS = {
    .validate_ota0 = mock_validate_ota0,
    .init_transport = mock_init_transport,
    .is_unversioned_c6 = mock_is_unversioned_c6,
    .get_init_fw_version = mock_get_init_fw_version,
    .get_rpc_fw_version = mock_get_rpc_fw_version,
    .ota_begin = mock_ota_begin,
    .ota_write = mock_ota_write,
    .ota_end = mock_ota_end,
    .ota_activate = mock_ota_activate,
    .delay_ms = mock_delay_ms,
    .set_boot_ota0 = mock_set_boot_ota0,
    .restart = mock_restart,
    .log_progress = mock_log_progress,
};

static uint8_t *make_payload(size_t len)
{
    uint8_t *buf = malloc(len);
    assert(buf != NULL);
    for (size_t i = 0; i < len; ++i)
        buf[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);
    buf[0] = 0xE9;
    return buf;
}

static void test_unversioned_factory_c6_upgrades_and_switches_ota0(void)
{
    const size_t len = 2500u; /* 2 full 1024B chunks + 452B tail */
    uint8_t *img = make_payload(len);
    mock_env_t m;
    mock_init(&m, len);
    m.unversioned_c6 = true;

    xt_c6_updater_report_t rep;
    xt_c6_updater_result_t rc = xt_c6_updater_run(&MOCK_OPS, &m, img, len, &rep);
    assert(rc == XT_C6_UPDATER_UPGRADED_SWITCHED_OTA0);
    assert(rep.unversioned_legacy == true);
    assert(rep.detected_version == 0);
    assert(rep.ota_performed == true);
    assert(rep.ota_activated == false); /* legacy 0.0.0 auto-activates on end */
    assert(rep.bytes_written == len);
    assert(m.rpc_calls == 0);
    assert(m.begin_calls == 1);
    assert(m.write_calls == 3);
    assert(m.end_calls == 1);
    assert(m.activate_calls == 0);
    assert(m.total_delay_ms == XT_C6_INIT_SETTLE_MS + XT_C6_ACTIVATE_SETTLE_MS);
    assert(m.set_boot_calls == 1);
    assert(m.restart_calls == 1);
    assert(m.written_len == len && memcmp(m.written_buf, img, len) == 0);

    mock_destroy(&m);
    free(img);
}

static void test_low_version_2_13_1_upgrades_with_activate_and_switches(void)
{
    const size_t len = 2048u;
    uint8_t *img = make_payload(len);
    mock_env_t m;
    mock_init(&m, len);
    m.has_init_tlv_ver = true;
    m.init_tlv_ver = XT_C6_VERSION_PACK(2, 13, 1);

    xt_c6_updater_report_t rep;
    xt_c6_updater_result_t rc = xt_c6_updater_run(&MOCK_OPS, &m, img, len, &rep);
    assert(rc == XT_C6_UPDATER_UPGRADED_SWITCHED_OTA0);
    assert(rep.version_from_init_tlv == true);
    assert(rep.detected_version == XT_C6_VERSION_PACK(2, 13, 1));
    assert(rep.ota_performed == true);
    assert(rep.ota_activated == true);
    assert(m.rpc_calls == 0);
    assert(m.begin_calls == 1);
    assert(m.write_calls == 2);
    assert(m.end_calls == 1);
    assert(m.activate_calls == 1);
    assert(m.set_boot_calls == 1);
    assert(m.restart_calls == 1);
    assert(memcmp(m.written_buf, img, len) == 0);

    mock_destroy(&m);
    free(img);
}

static void test_low_version_2_5_0_via_rpc_skips_activate(void)
{
    const size_t len = 1024u;
    uint8_t *img = make_payload(len);
    mock_env_t m;
    mock_init(&m, len);
    m.rpc_ver = XT_C6_VERSION_PACK(2, 5, 0);
    m.rpc_succeed_on_attempt = 2;

    xt_c6_updater_report_t rep;
    xt_c6_updater_result_t rc = xt_c6_updater_run(&MOCK_OPS, &m, img, len, &rep);
    assert(rc == XT_C6_UPDATER_UPGRADED_SWITCHED_OTA0);
    assert(rep.version_from_init_tlv == false);
    assert(rep.detected_version == XT_C6_VERSION_PACK(2, 5, 0));
    assert(rep.ota_activated == false);
    assert(m.rpc_calls == 2);
    assert(m.activate_calls == 0);
    assert(m.set_boot_calls == 1);
    assert(m.restart_calls == 1);

    mock_destroy(&m);
    free(img);
}

static void test_version_3_x_in_init_tlv_skips_ota_and_rpc_prevents_loop(void)
{
    const uint32_t versions[] = {
        XT_C6_VERSION_PACK(3, 0, 0),
        XT_C6_VERSION_PACK(3, 0, 7),
        XT_C6_VERSION_PACK(3, 1, 2),
        XT_C6_VERSION_PACK(4, 0, 0),
    };
    uint8_t *img = make_payload(512u);

    for (size_t i = 0; i < sizeof(versions) / sizeof(versions[0]); ++i) {
        mock_env_t m;
        mock_init(&m, 512u);
        m.has_init_tlv_ver = true;
        m.init_tlv_ver = versions[i];

        xt_c6_updater_report_t rep;
        xt_c6_updater_result_t rc = xt_c6_updater_run(&MOCK_OPS, &m, img, 512u, &rep);
        assert(rc == XT_C6_UPDATER_SKIPPED_SWITCHED_OTA0);
        assert(rep.version_from_init_tlv == true);
        assert(rep.detected_version == versions[i]);
        assert(rep.ota_performed == false);
        assert(m.rpc_calls == 0);
        assert(m.begin_calls == 0);
        assert(m.write_calls == 0);
        assert(m.end_calls == 0);
        assert(m.activate_calls == 0);
        assert(m.set_boot_calls == 1);
        assert(m.restart_calls == 1);
        mock_destroy(&m);
    }
    free(img);
}

static void test_ota_failures_never_switch_boot_slot(void)
{
    uint8_t *img = make_payload(2048u);

    /* 1. begin fails */
    {
        mock_env_t m;
        mock_init(&m, 2048u);
        m.unversioned_c6 = true;
        m.ota_begin_rc = -1;
        assert(xt_c6_updater_run(&MOCK_OPS, &m, img, 2048u, NULL) == XT_C6_UPDATER_ERR_OTA_BEGIN);
        assert(m.set_boot_calls == 0 && m.restart_calls == 0);
        mock_destroy(&m);
    }
    /* 2. write fails on chunk 2 */
    {
        mock_env_t m;
        mock_init(&m, 2048u);
        m.unversioned_c6 = true;
        m.ota_write_fail_at_call = 2;
        assert(xt_c6_updater_run(&MOCK_OPS, &m, img, 2048u, NULL) == XT_C6_UPDATER_ERR_OTA_WRITE);
        assert(m.end_calls == 0 && m.set_boot_calls == 0 && m.restart_calls == 0);
        mock_destroy(&m);
    }
    /* 3. end fails */
    {
        mock_env_t m;
        mock_init(&m, 2048u);
        m.unversioned_c6 = true;
        m.ota_end_rc = -1;
        assert(xt_c6_updater_run(&MOCK_OPS, &m, img, 2048u, NULL) == XT_C6_UPDATER_ERR_OTA_END);
        assert(m.set_boot_calls == 0 && m.restart_calls == 0);
        mock_destroy(&m);
    }
    /* 4. activate fails on 2.13.1 */
    {
        mock_env_t m;
        mock_init(&m, 2048u);
        m.has_init_tlv_ver = true;
        m.init_tlv_ver = XT_C6_VERSION_PACK(2, 13, 1);
        m.ota_activate_rc = -1;
        assert(xt_c6_updater_run(&MOCK_OPS, &m, img, 2048u, NULL) == XT_C6_UPDATER_ERR_OTA_ACTIVATE);
        assert(m.activate_calls == 1 && m.set_boot_calls == 0 && m.restart_calls == 0);
        mock_destroy(&m);
    }
    free(img);
}

static void test_invalid_or_mismatched_ota0_refuses_slot_switch(void)
{
    uint8_t *img = make_payload(1024u);

    /* Missing / unreadable ota_0 */
    {
        mock_env_t m;
        mock_init(&m, 1024u);
        m.ota0_valid_rc = -1;
        m.unversioned_c6 = true;
        assert(xt_c6_updater_run(&MOCK_OPS, &m, img, 1024u, NULL) == XT_C6_UPDATER_ERR_OTA0_INVALID);
        assert(m.init_calls == 0 && m.begin_calls == 0 && m.set_boot_calls == 0 && m.restart_calls == 0);
        mock_destroy(&m);
    }
    /* Legacy 2.x project_name mismatch ("xiaotai_esp32p4" != "xiaotai_app") */
    {
        mock_env_t m;
        mock_init(&m, 1024u);
        snprintf(m.ota0_project, sizeof(m.ota0_project), "%s", "xiaotai_esp32p4");
        m.has_init_tlv_ver = true;
        m.init_tlv_ver = XT_C6_VERSION_PACK(3, 0, 7);
        assert(xt_c6_updater_run(&MOCK_OPS, &m, img, 1024u, NULL) == XT_C6_UPDATER_ERR_OTA0_INVALID);
        assert(m.init_calls == 0 && m.set_boot_calls == 0 && m.restart_calls == 0);
        mock_destroy(&m);
    }
    /* Empty project_name */
    {
        mock_env_t m;
        mock_init(&m, 1024u);
        m.ota0_project[0] = '\0';
        assert(xt_c6_updater_run(&MOCK_OPS, &m, img, 1024u, NULL) == XT_C6_UPDATER_ERR_OTA0_INVALID);
        assert(m.set_boot_calls == 0 && m.restart_calls == 0);
        mock_destroy(&m);
    }
    /* ota_0 corrupted on re-check right before slot switch */
    {
        mock_env_t m;
        mock_init(&m, 1024u);
        m.has_init_tlv_ver = true;
        m.init_tlv_ver = XT_C6_VERSION_PACK(3, 0, 7);
        m.ota0_second_check_rc = -1;
        assert(xt_c6_updater_run(&MOCK_OPS, &m, img, 1024u, NULL) == XT_C6_UPDATER_ERR_OTA0_INVALID);
        assert(m.set_boot_calls == 0 && m.restart_calls == 0);
        mock_destroy(&m);
    }
    free(img);
}

static void test_power_loss_recovery_replay(void)
{
    uint8_t *img = make_payload(2048u);

    /* Boot 1: 0.0.0 C6 interrupted during write -> remains in factory */
    mock_env_t b1;
    mock_init(&b1, 2048u);
    b1.unversioned_c6 = true;
    b1.ota_write_fail_at_call = 1;
    assert(xt_c6_updater_run(&MOCK_OPS, &b1, img, 2048u, NULL) == XT_C6_UPDATER_ERR_OTA_WRITE);
    assert(b1.set_boot_calls == 0 && b1.restart_calls == 0);
    mock_destroy(&b1);

    /* Boot 2: power restored, C6 still 0.0.0, transfer completes but set_boot fails (simulating power loss) */
    mock_env_t b2;
    mock_init(&b2, 2048u);
    b2.unversioned_c6 = true;
    b2.set_boot_rc = -1;
    assert(xt_c6_updater_run(&MOCK_OPS, &b2, img, 2048u, NULL) == XT_C6_UPDATER_ERR_SET_BOOT);
    assert(b2.begin_calls == 1 && b2.end_calls == 1 && b2.restart_calls == 0);
    mock_destroy(&b2);

    /* Boot 3: C6 now runs 3.0.7, sends INIT TLV 0x00030007 -> skip OTA, no RPC V1, switch to ota_0 */
    mock_env_t b3;
    mock_init(&b3, 2048u);
    b3.has_init_tlv_ver = true;
    b3.init_tlv_ver = XT_C6_VERSION_PACK(3, 0, 7);
    assert(xt_c6_updater_run(&MOCK_OPS, &b3, img, 2048u, NULL) == XT_C6_UPDATER_SKIPPED_SWITCHED_OTA0);
    assert(b3.begin_calls == 0 && b3.rpc_calls == 0 && b3.set_boot_calls == 1 && b3.restart_calls == 1);
    mock_destroy(&b3);

    free(img);
}

static void test_edge_errors(void)
{
    uint8_t *img = make_payload(128u);
    mock_env_t m;
    mock_init(&m, 128u);

    assert(xt_c6_updater_run(NULL, &m, img, 128u, NULL) == XT_C6_UPDATER_ERR_INVALID_ARG);
    assert(xt_c6_updater_run(&MOCK_OPS, &m, NULL, 128u, NULL) == XT_C6_UPDATER_ERR_INVALID_ARG);
    assert(xt_c6_updater_run(&MOCK_OPS, &m, img, 0u, NULL) == XT_C6_UPDATER_ERR_INVALID_ARG);

    /* Unknown version: no INIT TLV, RPC fails 3x, not unversioned */
    assert(xt_c6_updater_run(&MOCK_OPS, &m, img, 128u, NULL) == XT_C6_UPDATER_ERR_VERSION_UNKNOWN);
    assert(m.rpc_calls == (int)XT_C6_RPC_MAX_ATTEMPTS);
    assert(m.begin_calls == 0 && m.set_boot_calls == 0 && m.restart_calls == 0);

    /* Transport init fails */
    mock_destroy(&m);
    mock_init(&m, 128u);
    m.transport_rc = -1;
    assert(xt_c6_updater_run(&MOCK_OPS, &m, img, 128u, NULL) == XT_C6_UPDATER_ERR_TRANSPORT);
    assert(m.begin_calls == 0 && m.set_boot_calls == 0 && m.restart_calls == 0);

    assert(strcmp(xt_c6_updater_result_name(XT_C6_UPDATER_SKIPPED_SWITCHED_OTA0), "skipped-switched-ota0") == 0);
    assert(strcmp(xt_c6_updater_result_name(XT_C6_UPDATER_UPGRADED_SWITCHED_OTA0), "upgraded-switched-ota0") == 0);

    mock_destroy(&m);
    free(img);
}

int main(void)
{
    test_unversioned_factory_c6_upgrades_and_switches_ota0();
    test_low_version_2_13_1_upgrades_with_activate_and_switches();
    test_low_version_2_5_0_via_rpc_skips_activate();
    test_version_3_x_in_init_tlv_skips_ota_and_rpc_prevents_loop();
    test_ota_failures_never_switch_boot_slot();
    test_invalid_or_mismatched_ota0_refuses_slot_switch();
    test_power_loss_recovery_replay();
    test_edge_errors();
    printf("c6_factory_updater_fsm_test: all assertions passed\n");
    return 0;
}
