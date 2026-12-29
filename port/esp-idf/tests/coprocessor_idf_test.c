// SPDX-License-Identifier: MIT
#include <assert.h>
#include <string.h>
#include "../include/bus_idf.h"
#include "bus_internal.h"
#include "xiaotai/port/coprocessor.h"

/* Other capabilities in the real registry. */
const xiaotai_gpio_ops_t bus_gpio = {0};
const xiaotai_kv_ro_ops_t bus_kv_ro = {0};
const xiaotai_pwm_config_ops_t bus_pwm = {0};
const xiaotai_i2c_ops_t bus_i2c = {0};
const xiaotai_spi_ops_t bus_spi = {0};

#ifndef BUS_COPROCESSOR
int main(void)
{
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_COPROCESSOR));
    return 0;
}
#else
#include "eh_host_core.h"
#include "eh_host_mcu_transport_init_event.h"
#include "eh_host_mcu_transport_state.h"
#include "eh_host_sys.h"
#include "sdkconfig.h"
#include "xiaotai/port/os.h"

static int64_t now, fw_us, app_us;
static bool tx, drop_during_read, omit_digest;
static int init_error;
static esp_err_t fw_error, app_error;

int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms) { now += ms * 1000; }
int eh_host_wait_auto_init_ready(uint32_t ms) { (void)ms; return init_error; }
int eh_host_mcu_transport_state_is_tx_ready(void) { return tx; }
uint8_t eh_host_mcu_transport_get_chip_id(void) { return 42; }

esp_err_t eh_host_sys_get_cp_fw_version(eh_host_coprocessor_fwver_t *fw)
{
    now += fw_us;
    *fw = (eh_host_coprocessor_fwver_t){3, 0, 7};
    return fw_error;
}

esp_err_t eh_host_sys_get_cp_app_desc(esp_hosted_app_desc_t *app)
{
    now += app_us;
    if (drop_during_read) tx = false;
    strcpy(app->project_name, "radio");
    strcpy(app->version, "v2");
    strcpy(app->idf_ver, "sdk6");
    if (!omit_digest) app->app_elf_sha256[0] = 0xab;
    return app_error;
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_COPROCESSOR);
    assert(cap && cap->ops && (cap->features & XIAOTAI_COPROCESSOR_IDENTITY));
    const xiaotai_coprocessor_ops_t *ops = cap->ops;
    char text[4][33];
    xiaotai_coprocessor_identity_t out = {sizeof(out), sizeof(text[0]), text[0], text[1], text[2], text[3], {0}};
    uint32_t chip = 99;
    assert(ops->wait_ready(0, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->identify(&out) == XIAOTAI_ERR_INVALID_STATE);
    init_error = -1;
    tx = true;
    assert(ops->wait_ready(0, &chip) == XIAOTAI_ERR_TIMEOUT && chip == 99);
    init_error = 0;
    tx = false;
    assert(ops->wait_ready(2, &chip) == XIAOTAI_ERR_TIMEOUT && now == 2000 && chip == 99);
    tx = true;
    assert(ops->wait_ready(0, &chip) == XIAOTAI_OK && chip == 42);
    assert(ops->identify(NULL) == XIAOTAI_ERR_INVALID_ARG);
    out.struct_size--;
    assert(ops->identify(&out) == XIAOTAI_ERR_INVALID_SIZE);
    out.struct_size++;
    out.protocol = NULL;
    assert(ops->identify(&out) == XIAOTAI_ERR_INVALID_ARG);
    out.protocol = text[3];

    /* Scheduling can delay either successful reply beyond the RPC deadline. */
    const int64_t deadline = CONFIG_ESP_HOSTED_HOST_RPC_TIMEOUT_MS * 1000;
    fw_us = deadline;
    app_us = deadline + 1;
    assert(ops->identify(&out) == XIAOTAI_OK);
    assert(!strcmp(out.project, "radio") && !strcmp(out.version, "v2"));
    assert(!strcmp(out.platform, "sdk6") && !strcmp(out.protocol, "3.0.7"));
    assert(out.elf_sha256[0] == 0xab);

    /* Req_AppGetDesc may leave the entire digest unwritten. */
    omit_digest = true;
    memset(out.elf_sha256, 0x55, sizeof(out.elf_sha256));
    assert(ops->identify(&out) == XIAOTAI_OK);
    assert(!strcmp(out.project, "radio") && !strcmp(out.version, "v2"));
    assert(!strcmp(out.protocol, "3.0.7"));
    for (size_t i = 0; i < sizeof(out.elf_sha256); ++i) assert(out.elf_sha256[i] == 0);
    omit_digest = false;

    memset(text, 0x55, sizeof(text));
    memset(out.elf_sha256, 0x55, sizeof(out.elf_sha256));
    fw_error = ESP_FAIL;
    assert(ops->identify(&out) == XIAOTAI_ERR_TIMEOUT);
    fw_us = deadline - 1;
    assert(ops->identify(&out) == XIAOTAI_FAIL);
    fw_error = ESP_OK;
    app_error = ESP_FAIL;
    assert(ops->identify(&out) == XIAOTAI_ERR_TIMEOUT);
    app_us = 0;
    assert(ops->identify(&out) == XIAOTAI_FAIL);
    app_error = ESP_ERR_TIMEOUT;
    assert(ops->identify(&out) == XIAOTAI_ERR_TIMEOUT);
    app_error = ESP_ERR_NOT_FOUND;
    assert(ops->identify(&out) == XIAOTAI_ERR_NOT_FOUND);
    app_error = ESP_OK;
    drop_during_read = true;
    assert(ops->identify(&out) == XIAOTAI_ERR_INVALID_STATE);
    tx = true;
    drop_during_read = false;
    assert(ops->identify(&out) == XIAOTAI_ERR_INVALID_STATE);
    for (size_t i = 0; i < sizeof(text); ++i) assert(((char *)text)[i] == 0x55);
    for (size_t i = 0; i < sizeof(out.elf_sha256); ++i) assert(out.elf_sha256[i] == 0x55);
    assert(ops->wait_ready(UINT32_MAX, &chip) == XIAOTAI_OK);
    assert(ops->identify(&out) == XIAOTAI_OK);
    return 0;
}
#endif
