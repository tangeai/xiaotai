// SPDX-License-Identifier: MIT
#pragma once
/* The chip's own Wi-Fi as a network part (xiaotai_network_t, kind
 * XIAOTAI_NETWORK_WIFI): nothing to prepare, the network engine (net/) drives
 * the radio through its Wi-Fi driver. Optionally the network the system that
 * installed this application keeps (a launcher, such as a board's own boot
 * menu) in a key-value store partition of its own: launcher_network() reads
 * it there, read only, and never writes the partition. Plain C, no platform
 * types. */
#include <stdint.h>
#include "xiaotai/hal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t provisioning;             /* XIAOTAI_PROVISION_* the board supports */
    /* The launcher's store (static strings): partition, namespace and the two
     * string keys. store NULL: the device has no launcher. */
    const char *store, *space, *ssid_key, *password_key;
} xiaotai_network_wifi_config_t;

/* [board] Creates the part; touches no hardware. The configuration is copied
 * (the strings are not). *out lives for the whole run. */
xiaotai_err_t xiaotai_network_wifi_create(const xiaotai_network_wifi_config_t *config,
                                          const xiaotai_network_t **out);

/* [any] One line: provisioning, launcher store and how its last read went. */
void xiaotai_network_wifi_report(const xiaotai_network_t *network, xiaotai_hal_write_fn_t write, void *ctx);

#ifdef __cplusplus
}
#endif
