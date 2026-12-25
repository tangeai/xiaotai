// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/err.h"

/* Station managed by the device's native supplicant and profile manager.
 * Glue supplies the interface address before net.init, then the latest
 * snapshot on each bounded poll. No credentials cross this interface.
 * Detach the producer before shutting down the network worker. */
#ifdef __cplusplus
extern "C" {
#endif
xiaotai_err_t xt_managed_station_configure(const char *mac);
void xt_managed_station_update(const char *ssid, const char *ipv4);
void xt_managed_station_detach(void);
#ifdef __cplusplus
}
#endif
