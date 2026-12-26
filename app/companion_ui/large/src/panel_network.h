// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

/* Displayable network identities. These values are not a driver ABI.
 * Do not publish passwords, radio handles or binary MAC addresses. */
enum { APP_WIFI_MAX_APS = 32, APP_WIFI_SSID_BYTES = 32 };
typedef enum {
    APP_WIFI_OPEN,
    APP_WIFI_WPA_PSK,
    APP_WIFI_WPA2_PSK,
    APP_WIFI_WPA_WPA2,
    APP_WIFI_WPA3,
    APP_WIFI_WPA2_WPA3,
    APP_WIFI_UNSUPPORTED
} AppWifiSecurity;
typedef struct {
    char ssid[APP_WIFI_SSID_BYTES + 1];
    AppWifiSecurity security;
    uint64_t list_revision;
    int signal_dbm;
    int saved; /* 0 unknown, 1 saved, 2 authentication rejected */
} AppWifiAccessPoint;
typedef enum {
    APP_NETWORK_STARTING,
    APP_NETWORK_DISCONNECTED,
    APP_NETWORK_CONNECTED,
    APP_NETWORK_STOPPED
} AppNetworkState;
typedef struct {
    AppNetworkState state;
    int scanning, connecting, automatic_connecting, has_ip, saved;
    char current_ssid[APP_WIFI_SSID_BYTES + 1], connecting_ssid[APP_WIFI_SSID_BYTES + 1];
    AppWifiSecurity current_security;
    char ipv4[16], status[96], error[160];
    uint64_t list_revision;
    uint64_t forget_generation, manual_wrong_key_generation;
    int forget_result;
    size_t ap_count;
    AppWifiAccessPoint aps[APP_WIFI_MAX_APS];
} AppNetworkSnapshot;
