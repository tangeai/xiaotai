// SPDX-License-Identifier: MIT
#pragma once
/* Internal declaration for L4a read-only network snapshot projection
 * (net/src/live_network.c). */
#include "xiaotai/framework.h"
#include "xiaotai/net_live.h"
#include "xiaotai/net.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Internal read-only getter for the safely copied discovery URL ("" when unset). */
const char *net_live_discovery_url(void);

/* Pure projection helper for deterministic field/truncation unit tests. */
void net_live_project(const xiaotai_net_status_t *status,
                      const xiaotai_net_provision_status_t *provision,
                      xiaotai_live_network_t *out);

#ifdef __cplusplus
}
#endif
