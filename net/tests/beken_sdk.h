// SPDX-License-Identifier: MIT
#pragma once
/* Minimal station event and scan fixture. No target headers in host tests. */
#include <arpa/inet.h>
#include <assert.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "xiaotai/port/log.h"

#define BK_ERR_TIMEOUT (-0x1000 - 6)
extern int status_rc, status_state, config_rc;
extern int scan_start_rc, scan_stop_rc, scan_result_rc;
extern unsigned status_calls;
extern char ipc_log[160];
#undef XIAOTAI_LOG_PORT
#define XIAOTAI_LOG_PORT(level, letter, tag, ...) ((void)snprintf(ipc_log, sizeof ipc_log, __VA_ARGS__))

enum { BK_OK, BK_ERR_EVENT_CB_EXIST, BK_ERR_WIFI_NOT_INIT, BK_ERR_WIFI_STA_NOT_STARTED, BK_ERR_WIFI_AP_NOT_STARTED };
enum { EVENT_MOD_NETIF, EVENT_MOD_WIFI, NETIF_IF_STA, NETIF_IF_AP };
enum { EVENT_WIFI_STA_CONNECTED, EVENT_WIFI_STA_DISCONNECTED, EVENT_WIFI_SCAN_DONE, EVENT_NETIF_GOT_IP4 };
enum {
    WIFI_REASON_NO_AP_FOUND,
    WIFI_REASON_WRONG_PASSWORD,
    WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT,
    WIFI_REASON_IEEE_802_1X_AUTH_FAILED,
    WIFI_REASON_BAD_CIPHER_OR_AKM,
    WIFI_REASON_BEACON_LOST,
    WIFI_REASON_DHCP_TIMEOUT,
    WIFI_REASON_DISCONNECT_BY_APP,
    WIFI_REASON_DEAUTH_LEAVING,
    WIFI_LINKSTATE_STA_DISCONNECTED,
    WIFI_LINKSTATE_STA_CONNECT_FAILED,
    WIFI_LINKSTATE_STA_CONNECTING,
    WIFI_LINKSTATE_STA_CONNECTED,
    WIFI_LINKSTATE_STA_GOT_IP
};
enum {
    WIFI_SECURITY_NONE,
    WIFI_SECURITY_WEP,
    WIFI_SECURITY_WPA_TKIP,
    WIFI_SECURITY_WPA_AES,
    WIFI_SECURITY_WPA_MIXED,
    WIFI_SECURITY_WPA2_TKIP,
    WIFI_SECURITY_WPA2_AES,
    WIFI_SECURITY_WPA2_MIXED,
    WIFI_SECURITY_WPA3_SAE,
    WIFI_SECURITY_WPA3_WPA2_MIXED,
    WIFI_SECURITY_EAP,
    WIFI_SECURITY_OWE,
    WIFI_SECURITY_AUTO
};
typedef int wifi_security_t;
typedef int event_module_t;
typedef int (*event_cb_t)(void *, event_module_t, int, void *);
typedef struct {
    char ssid[33];
} wifi_event_sta_connected_t;
typedef struct {
    int disconnect_reason;
    bool local_generated;
} wifi_event_sta_disconnected_t;
typedef struct {
    int netif_if;
} netif_event_got_ip4_t;
typedef struct {
    char ip[16], mask[16], gateway[16], dns[16];
} netif_ip4_config_t;
typedef struct {
    char ssid[33], password[65];
    uint8_t bssid[6];
    int security, auto_reconnect_count;
    bool disable_auto_reconnect_after_disconnect, is_not_support_auto_fci;
} wifi_sta_config_t;
typedef struct {
    char ssid[33], password[65];
    int security, channel, max_con, disable_dns_server;
} wifi_ap_config_t;
#define WIFI_DEFAULT_AP_CONFIG()                                                                                  \
    {                                                                                                             \
        0                                                                                                         \
    }
typedef struct {
    uint8_t bssid[6];
    char ssid[33];
    int state, rssi, security;
} wifi_link_status_t;
typedef struct {
    char ssid[33];
    uint8_t bssid[6];
    int channel, security, rssi;
} wifi_scan_ap_info_t;
typedef struct {
    int ap_num;
    wifi_scan_ap_info_t *aps;
} wifi_scan_result_t;
typedef uint32_t ip_addr_t;
#define DNS_MAX_SERVERS 2
#define ip_addr_isany(p) (!*(p))
#define ipaddr_aton(s, p) inet_pton(AF_INET, (s), (p))
extern event_cb_t callbacks[4];
extern unsigned released_lists;
extern ip_addr_t servers[2];
extern unsigned dns_depth, dns_locks, starts, stops;
extern int scanned, negotiated, link_state;
extern bool stop_callback, silent_scan, query_failed;
extern unsigned scan_stops;
extern int second_security;
typedef struct { uint32_t scan_id, scan_use_time; } wifi_event_scan_done_t;
typedef struct { int state, reason_code; } wifi_linkstate_reason_t;
typedef struct { char ssid[33]; } wifi_scan_config_t;
#define LWIP_TCPIP_CORE_LOCKING 1
#define LOCK_TCPIP_CORE() do { assert(!dns_depth); ++dns_depth; ++dns_locks; } while (0)
#define UNLOCK_TCPIP_CORE() do { assert(dns_depth == 1); --dns_depth; } while (0)
static inline const ip_addr_t *dns_getserver(uint8_t i) { assert(dns_depth == 1); return &servers[i]; }
static inline void dns_setserver(uint8_t i, const ip_addr_t *ip) { assert(dns_depth == 1); servers[i] = *ip; }
static inline int bk_event_register_cb(int m, int id, event_cb_t cb, void *p)
{
    (void)m;
    (void)p;
    if (callbacks[id] == cb) return BK_ERR_EVENT_CB_EXIST;
    callbacks[id] = cb;
    return 0;
}
static inline int bk_event_unregister_cb(int m, int id, event_cb_t cb)
{
    (void)m;
    (void)cb;
    callbacks[id] = NULL;
    return 0;
}
static inline int bk_wifi_sta_pm_disable(void) { return 0; }
static inline int bk_wifi_sta_set_config(const wifi_sta_config_t *sta) { return sta->ssid[0] ? config_rc : -1; }
static inline int bk_wifi_sta_start(void) { ++starts; link_state = WIFI_LINKSTATE_STA_CONNECTING; return 0; }
static inline int bk_wifi_sta_stop(void)
{
    ++stops;
    link_state = WIFI_LINKSTATE_STA_DISCONNECTED;
    if (stop_callback) callbacks[EVENT_WIFI_STA_DISCONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, NULL);
    return 0;
}
static inline int bk_wifi_sta_get_linkstate_with_reason(wifi_linkstate_reason_t *info)
{
    if (query_failed) return -1;
    info->state = link_state;
    return BK_OK;
}
static inline int bk_wifi_sta_get_link_status(wifi_link_status_t *l)
{
    ++status_calls;
    if (status_rc) return status_rc;
    l->state = status_state;
    strcpy(l->ssid, "one");
    l->security = negotiated;
    l->bssid[0] = second_security ? 4 : 2;
    l->rssi = -54;
    return 0;
}
static inline int bk_wifi_sta_get_mac(uint8_t *mac)
{
    memset(mac, 1, 6);
    return 0;
}
static inline int bk_netif_get_ip4_config(int idx, netif_ip4_config_t *ip)
{
    (void)idx;
    assert(idx == NETIF_IF_STA);
    strcpy(ip->ip, "10.0.0.2");
    strcpy(ip->gateway, "10.0.0.1");
    return 0;
}
static inline int bk_netif_set_ip4_config(int idx, netif_ip4_config_t *ip)
{
    return idx != NETIF_IF_AP || strcmp(ip->ip, ip->gateway);
}
static inline int bk_wifi_ap_set_config(wifi_ap_config_t *ap) { return !ap->ssid[0]; }
static inline int bk_wifi_ap_start(void) { return 0; }
static inline int bk_wifi_ap_stop(void) { return 0; }
static inline int bk_wifi_scan_start(const wifi_scan_config_t *p)
{
    if (scan_start_rc) return scan_start_rc;
    if (p && !silent_scan) callbacks[EVENT_WIFI_SCAN_DONE](NULL, EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE, NULL);
    return BK_OK;
}
static inline int bk_wifi_scan_stop(void) { ++scan_stops; return scan_stop_rc; }
static inline int bk_wifi_scan_get_result(wifi_scan_result_t *list)
{
    if (scan_result_rc) return scan_result_rc;
    static wifi_scan_ap_info_t aps[] = {
        {.ssid = ""}, {.ssid = "one", .security = WIFI_SECURITY_WPA2_AES}, {.ssid = "two"}};
    aps[1].security = scanned;
    aps[1].bssid[0] = 2;
    strcpy(aps[2].ssid, second_security ? "one" : "two");
    aps[2].security = second_security;
    aps[2].bssid[0] = 4;
    list->aps = aps;
    list->ap_num = 3;
    return 0;
}
static inline void bk_wifi_scan_free_result(wifi_scan_result_t *list)
{
    (void)list;
    assert(list->aps);
    ++released_lists;
}
