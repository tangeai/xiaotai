// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#define XT_WIFI_MAX_APS 32
#define XT_WIFI_SSID_BYTES 32

typedef enum {
    XT_WIFI_OPEN = 0,
    XT_WIFI_WPA_PSK,
    XT_WIFI_WPA2_PSK,
    XT_WIFI_UNSUPPORTED
} XtWifiSecurity;

typedef struct {
    char ssid[XT_WIFI_SSID_BYTES + 1];
    char bssid[18];
    int signal_dbm;
    XtWifiSecurity security;
    int saved; /* 0 absent, 1 usable, 2 stored but last authentication rejected. */
} XtWifiAccessPoint;

typedef enum {
    XT_NETWORK_STARTING = 0,
    XT_NETWORK_DISCONNECTED,
    XT_NETWORK_CONNECTED,
    XT_NETWORK_STOPPED
} XtNetworkState;

typedef struct {
    uint64_t generation;
    XtNetworkState state;
    int scanning;
    int connecting;
    int has_ip;
    int saved;
    char current_ssid[XT_WIFI_SSID_BYTES + 1];
    char ipv4[16];
    char status[96];
    char error[160]; /* Fixed diagnostics only; never contains a password. */
    size_t ap_count;
    XtWifiAccessPoint aps[XT_WIFI_MAX_APS];
    int automatic_connecting; /* saved-profile startup attempt; manual selection can replace it */
    XtWifiSecurity current_security; /* STATUS of the active association, otherwise XT_WIFI_UNSUPPORTED. */
    uint64_t forget_generation; /* Incremented for each completed queued forget. */
    int forget_result; /* 0 or negative errno, valid at forget_generation > 0. */
    uint64_t manual_wrong_key_generation; /* One event per user-selected attempt rejected for WRONG_KEY. */
    char connecting_ssid[XT_WIFI_SSID_BYTES + 1]; /* Actual candidate, lease check or rollback destination; empty if unknown/idle. */
} XtNetworkSnapshot;

typedef struct {
    char ssid[XT_WIFI_SSID_BYTES + 1];
    char password[65]; /* WPA passphrase 8..63 bytes or 64 hexadecimal PSK. */
    XtWifiSecurity security;
    int hidden;
} XtWifiConnectRequest;
