// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/wifi_types.h"

/* Optional asynchronous provisioning service. The embedding owns this table
 * until terminal release. All mutations are admitted on the framework owner.
 * Queries must only return data from the worker's published cache. */
typedef struct {
    int (*snapshot)(XtNetworkSnapshot *out);
    int (*is_saved)(const char *ssid,XtWifiSecurity security);
    int (*scan)(void);
    int (*connect)(const XtWifiConnectRequest *request);
    int (*saved)(const char *ssid,XtWifiSecurity security);
    int (*forget)(const char *ssid,XtWifiSecurity security,int allow_current);
} XtConnectivity;
