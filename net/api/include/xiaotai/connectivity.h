// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/provisioning_types.h"

/* Optional asynchronous provisioning service. The embedding owns this table
 * until terminal release. All mutations are admitted on the framework owner.
 * Queries must only return data from the worker's published cache. */
typedef struct {
    int (*snapshot)(AppNetworkSnapshot *out);
    int (*is_saved)(const char *ssid,AppWifiSecurity security);
    int (*scan)(void);
    int (*connect)(const char *ssid, AppWifiSecurity security, int hidden, const char *password);
    int (*saved)(const char *ssid,AppWifiSecurity security);
    int (*forget)(const char *ssid,AppWifiSecurity security,int allow_current);
} XtConnectivity;
