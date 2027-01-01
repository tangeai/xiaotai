// SPDX-License-Identifier: MIT
#pragma once
/* The network part of a Wi-Fi coprocessor reached through ESP-Hosted
 * (xiaotai_network_t, kind XIAOTAI_NETWORK_WIFI_COPROCESSOR).
 *
 * prepare() waits for the host link to the coprocessor (ESP-Hosted starts it
 * at boot: reset, bus handshake), then reads the coprocessor's identity: its
 * application descriptor (project, version, SDK version, ELF digest) and the
 * Hosted protocol version. It never writes the coprocessor: firmware updates
 * are not offered by this part yet (coprocessor_update is NULL). The bus, its
 * pins and the reset line are the firmware project's ESP-Hosted
 * configuration; only what the engine needs beyond that is configured here.
 * Plain C, no platform types. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_network;

typedef struct {
    uint32_t link_timeout_ms;    /* prepare() waits this long for the link; 0: 10000 */
    uint32_t provisioning;       /* XIAOTAI_PROVISION_* the board supports */
    bool tx_buffers_on_demand;   /* see xiaotai_network_wifi_t */
} xiaotai_coprocessor_hosted_config_t;

/* Creates the part (once; no I/O). */
xiaotai_err_t xiaotai_coprocessor_hosted_create(const xiaotai_coprocessor_hosted_config_t *config,
                                                const struct xiaotai_network **network);

/* One line: link state, coprocessor chip, identity and counters. */
void xiaotai_coprocessor_hosted_report(const struct xiaotai_network *network,
                                       void (*write)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif
