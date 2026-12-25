// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/wifi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The platform selects the interface and persistent profile store.
 * A timeout of zero selects its default. Requests are copied. Admission
 * returns zero or a negative errno and does not imply association. */
int xt_wifi_start(unsigned connect_timeout_ms);
void xt_wifi_stop(void);
int xt_wifi_snapshot(XtNetworkSnapshot *out);
int xt_wifi_request_scan(void);
int xt_wifi_request_connect(const XtWifiConnectRequest *request);
int xt_wifi_request_saved(const char *ssid, XtWifiSecurity security);
int xt_wifi_is_saved(const char *ssid, XtWifiSecurity security); /* Cached exact identity, including rejected keys. */
int xt_wifi_request_forget(const char *ssid, XtWifiSecurity security, int allow_current);
int xt_wifi_request_disconnect(void);
/* Policy chosen by the network owner. A hold forbids disruptive recovery
 * while preserving evidence of a reachable path. Flags may be combined. */
enum { XT_WIFI_PATH_CONFIRMED = 1u, XT_WIFI_HOLD_LINK = 2u };
void xt_wifi_set_link_policy(unsigned flags);

#ifdef __cplusplus
}
#endif
