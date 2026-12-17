// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/network_wifi.h. The launcher's store is an NVS
 * partition of its own, opened read only for each read and closed again: it
 * costs no memory while unused. */
#include "xiaotai/drivers/network_wifi.h"

#include <stdio.h>
#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"
#include "xiaotai/port/mem.h"

typedef struct {
    xiaotai_network_t part;
    xiaotai_network_wifi_config_t config;
    uint32_t reads;
    xiaotai_err_t last;
} wifi_t;

static xiaotai_err_t from_esp(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return XIAOTAI_OK;
    case ESP_ERR_NOT_FOUND:
    case ESP_ERR_NVS_NOT_FOUND:
    case ESP_ERR_NVS_PART_NOT_FOUND: return XIAOTAI_ERR_NOT_FOUND;
    case ESP_ERR_NVS_INVALID_LENGTH: return XIAOTAI_ERR_INVALID_SIZE;
    case ESP_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    default: return XIAOTAI_FAIL;
    }
}

static xiaotai_err_t launcher_network(void *self, char *ssid, size_t ssid_capacity, char *password,
                                      size_t password_capacity)
{
    wifi_t *w = self;
    if (!ssid || !password || !ssid_capacity || !password_capacity) return XIAOTAI_ERR_INVALID_ARG;
    memset(ssid, 0, ssid_capacity);
    memset(password, 0, password_capacity);
    const xiaotai_network_wifi_config_t *c = &w->config;
    esp_err_t err = nvs_flash_init_partition(c->store);
    if (err == ESP_OK) {
        nvs_handle_t handle;
        err = nvs_open_from_partition(c->store, c->space, NVS_READONLY, &handle);
        if (err == ESP_OK) {
            size_t size = ssid_capacity;
            err = nvs_get_str(handle, c->ssid_key, ssid, &size);
            size = password_capacity;
            if (err == ESP_OK) err = nvs_get_str(handle, c->password_key, password, &size);
            nvs_close(handle);
        }
        (void)nvs_flash_deinit_partition(c->store);
    }
    if (err != ESP_OK) {
        memset(ssid, 0, ssid_capacity);
        memset(password, 0, password_capacity);
    }
    ++w->reads;
    w->last = from_esp(err);
    return w->last;
}

xiaotai_err_t xiaotai_network_wifi_create(const xiaotai_network_wifi_config_t *config,
                                          const xiaotai_network_t **out)
{
    if (!config || !out || (config->store && (!config->space || !config->ssid_key || !config->password_key)))
        return XIAOTAI_ERR_INVALID_ARG;
    wifi_t *w = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*w));
    if (!w) return XIAOTAI_ERR_NO_MEM;
    w->config = *config;
    w->last = XIAOTAI_ERR_NOT_FOUND;
    w->part.desc = (xiaotai_network_desc_t){.kind = XIAOTAI_NETWORK_WIFI, .provisioning = config->provisioning};
    w->part.launcher_network = config->store ? launcher_network : NULL;
    w->part.self = w;
    *out = &w->part;
    return XIAOTAI_OK;
}

void xiaotai_network_wifi_report(const xiaotai_network_t *network, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!network || !write) return;
    const wifi_t *w = network->self;
    char line[128];
    if (w->config.store) {
        snprintf(line, sizeof(line), "network wifi (own radio): provisioning 0x%x, launcher store %s: %u reads, last 0x%x",
                 (unsigned)w->config.provisioning, w->config.store, (unsigned)w->reads, (unsigned)w->last);
    } else {
        snprintf(line, sizeof(line), "network wifi (own radio): provisioning 0x%x, no launcher",
                 (unsigned)w->config.provisioning);
    }
    write(ctx, line);
}
