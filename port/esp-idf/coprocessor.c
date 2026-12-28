// SPDX-License-Identifier: MIT
#include "coprocessor_internal.h"
#include "xiaotai/port/os.h"
#include "eh_host_core.h"
#include "eh_host_mcu_transport_init_event.h"
#include "eh_host_mcu_transport_state.h"
#include "eh_host_sys.h"
#include "sdkconfig.h"
#include <stdbool.h>
#include <stdio.h>

#ifdef CONFIG_ESP_HOSTED_HOST_RPC_TIMEOUT_MS
#define RPC_TIMEOUT_MS CONFIG_ESP_HOSTED_HOST_RPC_TIMEOUT_MS
#else
#define RPC_TIMEOUT_MS 5000U /* Hosted 3.0.7 default */
#endif

static bool ready;

static xiaotai_err_t wait_ready(uint32_t ms, uint32_t *chip)
{
    if (!chip) return XIAOTAI_ERR_INVALID_ARG;
    ready = false;
    const int64_t start = xiaotai_time_us();
    if (eh_host_wait_auto_init_ready(ms) != 0) return XIAOTAI_ERR_TIMEOUT;
    /* Auto-init latches success. After link loss also wait for live TX. */
    while (!eh_host_mcu_transport_state_is_tx_ready()) {
        if (ms != UINT32_MAX && xiaotai_time_us() - start >= (int64_t)ms * 1000)
            return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
    }
    *chip = eh_host_mcu_transport_get_chip_id();
    ready = true;
    return XIAOTAI_OK;
}

/* Hosted 3.0.7 also reports expired RPCs as ESP_FAIL. Budget each half
 * of the transaction using the same timeout as the native RPC client. */
static xiaotai_err_t link_result(esp_err_t err, int64_t start)
{
    if (err == ESP_ERR_INVALID_STATE || !eh_host_mcu_transport_state_is_tx_ready()) {
        ready = false;
        return XIAOTAI_ERR_INVALID_STATE;
    }
    /* A successful reply may be observed late after task preemption. */
    if (err == ESP_OK) return XIAOTAI_OK;
    if (err == ESP_ERR_TIMEOUT ||
        xiaotai_time_us() - start >= (int64_t)RPC_TIMEOUT_MS * 1000)
        return XIAOTAI_ERR_TIMEOUT;
    if (err == ESP_ERR_NOT_FOUND) return XIAOTAI_ERR_NOT_FOUND;
    return XIAOTAI_FAIL;
}

static xiaotai_err_t identify(xiaotai_coprocessor_identity_t *out)
{
    xiaotai_err_t err = identity_validate(out);
    if (err) return err;
    if (!ready || !eh_host_mcu_transport_state_is_tx_ready()) {
        ready = false;
        return XIAOTAI_ERR_INVALID_STATE;
    }

    /* Two bounded synchronous Hosted RPCs. Req_AppGetDesc comes from
     * the 3.0.7 overlay, never synthesize an app version from the link. */
    eh_host_coprocessor_fwver_t fw = {0};
    int64_t start = xiaotai_time_us();
    err = link_result(eh_host_sys_get_cp_fw_version(&fw), start);
    if (err) return err;
    esp_hosted_app_desc_t app = {0};
    start = xiaotai_time_us();
    err = link_result(eh_host_sys_get_cp_app_desc(&app), start);
    if (err) return err;
    char protocol[COPROCESSOR_LIMIT];
    snprintf(protocol, sizeof(protocol), "%u.%u.%u", (unsigned)fw.major1,
             (unsigned)fw.minor1, (unsigned)fw.patch1);
    return identity_publish(out, app.project_name, app.version, app.idf_ver,
                            protocol, app.app_elf_sha256);
}

const xiaotai_chip_cap_t *bus_coprocessor_query(void)
{
    static const xiaotai_coprocessor_ops_t ops = {wait_ready, identify};
    static const xiaotai_chip_cap_t cap = COPROCESSOR_CAP(ops);
    return &cap;
}
