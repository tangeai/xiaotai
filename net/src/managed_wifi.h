// SPDX-License-Identifier: MIT
#pragma once
/* Private to the network layer. Association, profile updates and DHCP
 * are serialized by one worker per process. Only the network owner may
 * start/stop it. No secrets or control socket paths go to the UI. */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XT_WIFI_MAX_APS 32
#define XT_WIFI_SSID_BYTES 32

typedef enum {
    XT_WIFI_OPEN = 0,
    XT_WIFI_WPA_PSK,
    XT_WIFI_WPA2_PSK,
    XT_WIFI_UNSUPPORTED,
    /* These scan identities are read-only. Keep legacy saved values unchanged. */
    XT_WIFI_WEP,
    XT_WIFI_SAE,
    XT_WIFI_ENTERPRISE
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

typedef struct {
    const char *interface, *state_dir, *run_dir;
    const char *control_dir; /* NULL uses the system supplicant directory. */
    unsigned timeout_ms;
} XtWifiOptions;

/* The platform selects the interface and persistent profile store.
 * A timeout of zero selects its default. Requests are copied. Admission
 * returns zero or a negative errno and does not imply association. */
int xt_wifi_start(const XtWifiOptions *options);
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
