// SPDX-License-Identifier: MIT
/* Portable L5 Wi-Fi network part adapter (xiaotai/drivers/network_wifi.h).
 * Pure C11; zero vendor SDK or RTOS headers. Reads optional read-only launcher
 * partition credentials via XIAOTAI_CHIP_KV_RO when supported by the platform,
 * explicitly rejects non-NULL config->store when KV_RO is absent, and wipes
 * both credential buffers on any read/validation failure without logging
 * credential contents. */
#include "xiaotai/drivers/network_wifi.h"
#include "xiaotai/hal.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/port/chip.h"
#include "xiaotai/port/kv_ro.h"
#include "xiaotai/port/mem.h"

extern const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

enum {
    NETWORK_WIFI_KV_RO_TIMEOUT_MS = 5000U,
};

typedef struct {
    xiaotai_network_t part;
    xiaotai_network_wifi_config_t config;
    const xiaotai_kv_ro_ops_t *kv_ro;
    uint32_t reads;
    xiaotai_err_t last;
} wifi_t;

#ifdef XIAOTAI_NETWORK_WIFI_TEST
static xiaotai_chip_query_t s_test_query;

void xiaotai_network_wifi_test_set_query(xiaotai_chip_query_t fn);
void xiaotai_network_wifi_test_destroy(const xiaotai_network_t *network);

void xiaotai_network_wifi_test_set_query(xiaotai_chip_query_t fn) { s_test_query = fn; }

void xiaotai_network_wifi_test_destroy(const xiaotai_network_t *network)
{
    if (!network || !network->self) return;
    xiaotai_mem_free(network->self);
}
#endif

static const xiaotai_chip_cap_t *query_chip(uint32_t id)
{
#ifdef XIAOTAI_NETWORK_WIFI_TEST
    if (s_test_query) return s_test_query(id);
#endif
    return xiaotai_chip_query(id);
}

static void wipe_bytes(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0U;
    }
}

static xiaotai_err_t launcher_network(void *self, char *ssid, size_t ssid_capacity, char *password,
                                      size_t password_capacity)
{
    wifi_t *w = (wifi_t *)self;
    if (!w || !ssid || !password || !ssid_capacity || !password_capacity) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    wipe_bytes(ssid, ssid_capacity);
    wipe_bytes(password, password_capacity);

    const xiaotai_network_wifi_config_t *c = &w->config;
    xiaotai_err_t err = XIAOTAI_ERR_NOT_SUPPORTED;
    if (w->kv_ro && w->kv_ro->get_str && c->store && c->space && c->ssid_key && c->password_key) {
        err = w->kv_ro->get_str(c->store, c->space, c->ssid_key, ssid, ssid_capacity,
                                NETWORK_WIFI_KV_RO_TIMEOUT_MS);
        if (err == XIAOTAI_OK && memchr(ssid, '\0', ssid_capacity) == NULL) {
            err = XIAOTAI_ERR_INVALID_SIZE;
        }
        if (err == XIAOTAI_OK) {
            err = w->kv_ro->get_str(c->store, c->space, c->password_key, password, password_capacity,
                                    NETWORK_WIFI_KV_RO_TIMEOUT_MS);
            if (err == XIAOTAI_OK && memchr(password, '\0', password_capacity) == NULL) {
                err = XIAOTAI_ERR_INVALID_SIZE;
            }
        }
    }
    if (err != XIAOTAI_OK) {
        wipe_bytes(ssid, ssid_capacity);
        wipe_bytes(password, password_capacity);
    }
    ++w->reads;
    w->last = err;
    return w->last;
}

xiaotai_err_t xiaotai_network_wifi_create(const xiaotai_network_wifi_config_t *config,
                                          const xiaotai_network_t **out)
{
    if (out) *out = NULL;
    if (!config || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (config->store &&
        (!*config->store || !config->space || !*config->space ||
         !config->ssid_key || !*config->ssid_key ||
         !config->password_key || !*config->password_key)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }

    const xiaotai_kv_ro_ops_t *kv_ro = NULL;
    if (config->store) {
        const xiaotai_chip_cap_t *cap = query_chip(XIAOTAI_CHIP_KV_RO);
        if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_KV_RO ||
            cap->major != 1U || !cap->ops || cap->ops_size < sizeof(xiaotai_kv_ro_ops_t)) {
            return XIAOTAI_ERR_NOT_SUPPORTED;
        }
        kv_ro = (const xiaotai_kv_ro_ops_t *)cap->ops;
        if (!kv_ro->get_str) return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    wifi_t *w = (wifi_t *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*w));
    if (!w) return XIAOTAI_ERR_NO_MEM;
    w->config = *config;
    w->kv_ro = kv_ro;
    w->last = XIAOTAI_ERR_NOT_FOUND;
    w->part.desc = (xiaotai_network_desc_t){
        .kind = XIAOTAI_NETWORK_WIFI,
        .provisioning = config->provisioning,
    };
    w->part.launcher_network = config->store ? launcher_network : NULL;
    w->part.self = w;
    *out = &w->part;
    return XIAOTAI_OK;
}

void xiaotai_network_wifi_report(const xiaotai_network_t *network, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!network || !write || !network->self) return;
    const wifi_t *w = (const wifi_t *)network->self;
    char line[128];
    if (w->config.store) {
        snprintf(line, sizeof(line),
                 "network wifi (own radio): provisioning 0x%x, launcher store %s: %u reads, last 0x%x",
                 (unsigned)w->config.provisioning, w->config.store, (unsigned)w->reads, (unsigned)w->last);
    } else {
        snprintf(line, sizeof(line), "network wifi (own radio): provisioning 0x%x, no launcher",
                 (unsigned)w->config.provisioning);
    }
    write(ctx, line);
}
