// SPDX-License-Identifier: MIT
#pragma once
/* Internal declaration for L4a read-only network snapshot projection
 * (net/src/live_network.c). Forward prototype matches live_assembly.h. */
#include "xiaotai/live_assembly.h"
#include "xiaotai/net.h"

#ifdef __cplusplus
extern "C" {
#endif

xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *out);

/* Pure projection helper for deterministic field/truncation unit tests. */
void net_live_project(const xiaotai_net_status_t *status,
                      const xiaotai_net_provision_status_t *provision,
                      xiaotai_live_network_t *out);

#ifdef __cplusplus
}
#endif
