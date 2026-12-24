// SPDX-License-Identifier: MIT
/* Portable L5 Wi-Fi network part adapter (xiaotai/drivers/network_wifi.h).
 * Pure C11; zero vendor SDK or RTOS headers. */
#include "xiaotai/drivers/network_wifi.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/port/mem.h"

typedef struct {
    xiaotai_network_t part;
    xiaotai_network_wifi_config_t config;
} bk_wifi_part_t;

xiaotai_err_t xiaotai_network_wifi_create(const xiaotai_network_wifi_config_t *config,
                                          const xiaotai_network_t **out)
{
    if (!config || !out || (config->store && (!config->space || !config->ssid_key || !config->password_key))) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    bk_wifi_part_t *w = (bk_wifi_part_t *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*w));
    if (!w) return XIAOTAI_ERR_NO_MEM;
    w->config = *config;
    w->part.desc = (xiaotai_network_desc_t){
        .kind = XIAOTAI_NETWORK_WIFI,
        .provisioning = config->provisioning,
    };
    w->part.self = w;
    *out = &w->part;
    return XIAOTAI_OK;
}

void xiaotai_network_wifi_report(const xiaotai_network_t *network, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!network || !write || !network->self) return;
    const bk_wifi_part_t *w = (const bk_wifi_part_t *)network->self;
    char line[128];
    snprintf(line, sizeof(line), "network wifi (own radio): provisioning 0x%x, no launcher",
             (unsigned)w->config.provisioning);
    write(ctx, line);
}
