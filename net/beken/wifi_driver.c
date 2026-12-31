// SPDX-License-Identifier: MIT
#include "net_platform.h"
#include "internal.h"
#include "wifi_policy.h"
#include "xiaotai/net_config.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"
#ifdef NET_WIFI_TEST
#include "beken_sdk.h"
#else
#include <components/event.h>
#include <components/netif.h>
#include <modules/wifi.h>
#include <lwip/dns.h>
#include <lwip/inet.h>
#include <lwip/tcpip.h>
#if !LWIP_TCPIP_CORE_LOCKING
#error "DNS fallback requires lwIP core locking"
#endif
#endif
#include <stdio.h>
#include <string.h>

/* 398cab28: wdrv_tx_msg's -3 (2 s without confirmation) is mapped to
 * BK_ERR_TIMEOUT by wifi_send_com_api_cmd. A disconnected STA replies BK_OK.
 * Keep the link's periodic signal deadline alive: emitting LOST would cancel
 * the only periodic probe, and STA stop/start can hide IPC failures. */
enum { IPC_BACKOFF_AT = 3, IPC_RESTART_AT = 6 };
#define IPC_PROBE_US      INT64_C(60000000)
#define IPC_MIN_STALL_US  INT64_C(180000000)
#define IPC_BOOT_GUARD_US INT64_C(600000000)

/* No SDK operation runs in a critical section. */
static struct {
    xiaotai_critical_t lock;
    net_wifi_flow_t flow;
    xiaotai_net_driver_start_t config;
    bool ap, checking, strict;
    char ssid[XIAOTAI_NET_SSID_MAX + 1];
    int64_t scan_started;
    int64_t restart_after, first_timeout, probe_after;
    unsigned timeouts, recoveries;
    bool restart_requested;
} wifi;

/* Other confirmed commands, including SDK callback queries, also prove
 * progress. Do not treat the unconditional OK of STA start/stop as a reply. */
static int ipc_reply(int rc)
{
    if (rc != BK_ERR_TIMEOUT) {
        xiaotai_critical_enter(&wifi.lock);
        wifi.timeouts = 0;
        wifi.probe_after = 0;
        xiaotai_critical_exit(&wifi.lock);
    }
    return rc;
}

/* Worker only. Continue observation through automatic joins if DHCP expires
 * and cancels signal sampling. Bursts of retries cannot bypass the time floor.
 * Do not wait on the network queue or initiate a restart from an SDK callback. */
static int ipc_probe(int rc, const char *operation)
{
    if (rc != BK_ERR_TIMEOUT) return ipc_reply(rc);
    const int64_t now = xiaotai_time_us();
    const char *action = NULL;
    xiaotai_critical_enter(&wifi.lock);
    if (wifi.restart_requested) {
        xiaotai_critical_exit(&wifi.lock);
        return rc;
    }
    const unsigned count = ++wifi.timeouts;
    if (count == 1) wifi.first_timeout = now;
    if (count >= IPC_BACKOFF_AT) wifi.probe_after = now + IPC_PROBE_US;
    if (count == IPC_BACKOFF_AT) {
        ++wifi.recoveries;
        action = "backoff";
    } else if (count >= IPC_RESTART_AT && now >= wifi.restart_after &&
               now - wifi.first_timeout >= IPC_MIN_STALL_US) {
        wifi.restart_requested = true;
        action = "restart";
    } else if (count == IPC_RESTART_AT) {
        action = "cooldown";
    }
    const bool restart = wifi.restart_requested;
    const unsigned recoveries = wifi.recoveries;
    xiaotai_critical_exit(&wifi.lock);
    if (action)
        XIAOTAI_LOGW("net", "wifi ipc op=%s action=%s timeouts=%u rc=%d recoveries=%u",
                     operation, action, count, rc, recoveries);
    if (restart) net_restart_required();
    return rc;
}

static void publish(const xiaotai_net_driver_event_t *e) { wifi.config.emit(wifi.config.emit_ctx, e); }

static xiaotai_net_loss_t classify(int reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
        return XIAOTAI_NET_LOSS_NOT_FOUND;
    case WIFI_REASON_WRONG_PASSWORD:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_IEEE_802_1X_AUTH_FAILED:
        return XIAOTAI_NET_LOSS_CREDENTIALS;
    case WIFI_REASON_BAD_CIPHER_OR_AKM:
        return XIAOTAI_NET_LOSS_SECURITY;
    case WIFI_REASON_BEACON_LOST:
        return XIAOTAI_NET_LOSS_SIGNAL;
    case WIFI_REASON_DHCP_TIMEOUT:
        return XIAOTAI_NET_LOSS_ADDRESS;
    default:
        return XIAOTAI_NET_LOSS_UNKNOWN;
    }
}

/* The split SDK's lwIP calls these application hooks on DHCP expiry.
 * The portable translator consumes the token once, including when the
 * regular disconnect event arrives later. */
static void dhcp_expired(void)
{
    if (!wifi.config.emit) return;
    xiaotai_net_driver_event_t e;
    xiaotai_critical_enter(&wifi.lock);
    bool send = net_wifi_flow_lost(&wifi.flow, XIAOTAI_NET_LOSS_ADDRESS, WIFI_REASON_DHCP_TIMEOUT, &e);
    xiaotai_critical_exit(&wifi.lock);
    if (send) publish(&e);
}

void wifi_netif_call_status_cb_when_sta_dhcp_timeout(void) { dhcp_expired(); }
void wifi_netif_notify_sta_disconnect(void) { dhcp_expired(); }

static void fallback_dns(void)
{
    const char *text = wifi.config.fallback_dns;
    if (!text || !*text)
        return;
    net_dns_state_t slots[NET_DNS_COUNT] = {0};
    /* With two slots the last one doubles as backup and fallback. */
    for (;;) {
        net_dns_plan_t plan = net_dns_plan(wifi.config.fallback_dns_rule, true, slots);
        unsigned index = plan.slot == NET_DNS_FALLBACK ? DNS_MAX_SERVERS - 1U : (unsigned)plan.slot;
        if (index >= DNS_MAX_SERVERS)
            return;
        if (plan.operation == NET_DNS_READ) {
            const ip_addr_t *ip = dns_getserver((uint8_t)index);
            slots[plan.slot] = !ip ? NET_DNS_FAILED : ip_addr_isany(ip) ? NET_DNS_EMPTY : NET_DNS_PRESENT;
        } else {
            ip_addr_t ip;
            if (plan.operation == NET_DNS_WRITE && ipaddr_aton(text, &ip))
                dns_setserver((uint8_t)index, &ip);
            return;
        }
    }
}

static void discard_scan(void)
{
    wifi_scan_result_t list = {0};
    (void)ipc_reply(bk_wifi_scan_get_result(&list));
    if (list.aps)
        bk_wifi_scan_free_result(&list);
}

static bool secure_mode(wifi_security_t mode)
{
    switch (mode) {
    case WIFI_SECURITY_WPA2_AES:
    case WIFI_SECURITY_WPA2_MIXED:
    case WIFI_SECURITY_WPA3_SAE:
    case WIFI_SECURITY_WPA3_WPA2_MIXED:
        return true;
    default:
        return false;
    }
}

static int on_event(void *ctx, event_module_t module, int id, void *data)
{
    (void)ctx;
    xiaotai_net_driver_event_t e = {0};
    bool send = false;
    if (module == EVENT_MOD_NETIF) {
        const netif_event_got_ip4_t *got = data;
        if (!got || got->netif_if != NETIF_IF_STA)
            return BK_OK;
        netif_ip4_config_t ip = {0};
        if (bk_netif_get_ip4_config(NETIF_IF_STA, &ip) != BK_OK)
            return BK_OK;
        uint32_t address = inet_addr(ip.ip), gateway = inet_addr(ip.gateway);
        if (!address || address == INADDR_NONE)
            return BK_OK;
        /* DHCP owns these slots on the TCP/IP thread. Keep the entire
         * read/plan/write transaction under its lock, outside wifi.lock. */
        LOCK_TCPIP_CORE();
        fallback_dns();
        UNLOCK_TCPIP_CORE();
        xiaotai_critical_enter(&wifi.lock);
        send = net_wifi_flow_address(&wifi.flow, address, NULL, &e);
        e.gateway_ipv4 = gateway == INADDR_NONE ? 0 : gateway;
        xiaotai_critical_exit(&wifi.lock);
    } else if (id == EVENT_WIFI_SCAN_DONE) {
        const wifi_event_scan_done_t *done = data;
        const int64_t now = xiaotai_time_us();
        xiaotai_critical_enter(&wifi.lock);
        /* CP uses a thread ID, not a per-request scan ID. A scan longer
         * than the current request started before it. */
        if (done && done->scan_use_time > now - wifi.scan_started) {
            xiaotai_critical_exit(&wifi.lock);
            return BK_OK;
        }
        if (wifi.checking) {
            wifi.checking = false;
            xiaotai_critical_exit(&wifi.lock);
            return BK_OK;
        }
        if (wifi.flow.scan_canceling) {
            /* Keep the cancellation visible until the old list is released. */
            xiaotai_critical_exit(&wifi.lock);
            discard_scan();
            xiaotai_critical_enter(&wifi.lock);
        }
        send = net_wifi_flow_scan_done(&wifi.flow, XIAOTAI_OK, &e);
        xiaotai_critical_exit(&wifi.lock);
    } else {
        xiaotai_critical_enter(&wifi.lock);
        const uint32_t token = wifi.flow.join;
        const bool strict = wifi.strict, leaving = wifi.flow.leaving, associated = wifi.flow.associated;
        xiaotai_critical_exit(&wifi.lock);
        if (!token) return BK_OK;
        if (id == EVENT_WIFI_STA_CONNECTED && data && !leaving) {
            const wifi_event_sta_connected_t *ap = data;
            wifi_link_status_t link = {0};
            bool valid = !strict || (ipc_reply(bk_wifi_sta_get_link_status(&link)) == BK_OK &&
                                     secure_mode(link.security));
            xiaotai_critical_enter(&wifi.lock);
            if (token == wifi.flow.join && !wifi.flow.leaving) {
                if (!valid || (strict && strncmp(link.ssid, wifi.ssid, sizeof wifi.ssid)))
                    send = net_wifi_flow_lost(&wifi.flow, XIAOTAI_NET_LOSS_SECURITY, 0, &e);
                else
                    send = net_wifi_flow_joined(&wifi.flow, (const uint8_t *)ap->ssid,
                                                strnlen(ap->ssid, sizeof ap->ssid), &e);
            }
            xiaotai_critical_exit(&wifi.lock);
            if (send && e.kind == XIAOTAI_NET_DRIVER_LOST) (void)bk_wifi_sta_stop();
        } else if (id == EVENT_WIFI_STA_DISCONNECTED) {
            const wifi_event_sta_disconnected_t *lost = data;
            const int reason = lost ? lost->disconnect_reason : 0;
            /* Disconnect events have no token. A queued stop from a retired
             * attempt must not terminate a new association. */
            if (!leaving) {
                wifi_linkstate_reason_t current = {0};
                if (!lost || reason == WIFI_REASON_DISCONNECT_BY_APP) return BK_OK;
                if (ipc_reply(bk_wifi_sta_get_linkstate_with_reason(&current)) != BK_OK) {
                    if (!associated || (lost->local_generated && reason == WIFI_REASON_DEAUTH_LEAVING)) return BK_OK;
                } else if (current.state != WIFI_LINKSTATE_STA_DISCONNECTED &&
                           current.state != WIFI_LINKSTATE_STA_CONNECT_FAILED) return BK_OK;
            }
            xiaotai_critical_enter(&wifi.lock);
            if (token == wifi.flow.join) send = net_wifi_flow_lost(&wifi.flow, classify(reason), reason, &e);
            xiaotai_critical_exit(&wifi.lock);
        }
    }
    if (send)
        publish(&e);
    return BK_OK;
}

static xiaotai_err_t start(void *self, const xiaotai_network_t *part, const xiaotai_net_driver_start_t *config)
{
    (void)self;
    if (!part || !config || !config->emit)
        return XIAOTAI_ERR_INVALID_ARG;
    static const struct {
        event_module_t module;
        int id;
    } hooks[] = {{EVENT_MOD_WIFI, EVENT_WIFI_STA_CONNECTED},
                 {EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED},
                 {EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE},
                 {EVENT_MOD_NETIF, EVENT_NETIF_GOT_IP4}};
    xiaotai_critical_init(&wifi.lock);
    wifi.timeouts = wifi.recoveries = 0;
    wifi.first_timeout = wifi.probe_after = 0;
    wifi.restart_requested = false;
    wifi.restart_after = xiaotai_time_us() + IPC_BOOT_GUARD_US;
    wifi.config = *config;
    unsigned i = 0;
    for (; i < sizeof hooks / sizeof hooks[0]; ++i) {
        if (bk_event_register_cb(hooks[i].module, hooks[i].id, on_event, NULL) != BK_OK)
            goto fail;
    }
    if (ipc_reply(bk_wifi_sta_pm_disable()) == BK_OK)
        return XIAOTAI_OK;
fail:
    while (i) {
        --i;
        (void)bk_event_unregister_cb(hooks[i].module, hooks[i].id, on_event);
    }
    return XIAOTAI_FAIL;
}

/* Worker only. A cancelled scan may never post DONE. Stop an orphaned
 * pure scan, but never take down an associated STA. Registration is a
 * synchronous FIFO barrier in bk_event, including for an existing callback. */
static xiaotai_err_t reserve_scan(uint32_t token)
{
    xiaotai_critical_enter(&wifi.lock);
    const bool canceling = wifi.flow.scan_canceling, linked = wifi.flow.join != 0;
    const int64_t started = wifi.scan_started;
    xiaotai_critical_exit(&wifi.lock);
    if (canceling) {
        if (linked && xiaotai_time_us() - started < (int64_t)XIAOTAI_NET_SCAN_TIMEOUT_MS * 1000)
            return XIAOTAI_ERR_BUSY;
        if (!linked) {
            const int stopped = bk_wifi_scan_stop();
            /* Token zero reserves a strict join. A failed stop leaves the
             * cancellation pending and can be the only IPC on every retry. */
            if ((token ? ipc_reply(stopped) : ipc_probe(stopped, "join_scan_stop")) != BK_OK)
                return XIAOTAI_FAIL;
        }
        int rc = bk_event_register_cb(EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE, on_event, NULL);
        if (rc != BK_OK && rc != BK_ERR_EVENT_CB_EXIST) return XIAOTAI_FAIL;
    }
    const int64_t now = xiaotai_time_us();
    xiaotai_critical_enter(&wifi.lock);
    bool busy = wifi.flow.scan || wifi.flow.scan_result || wifi.checking;
    if (!busy) {
        wifi.flow.scan_canceling = false;
        wifi.scan_started = now;
        wifi.flow.scan = token;
        wifi.checking = !token;
    }
    xiaotai_critical_exit(&wifi.lock);
    return busy ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

/* The supplicant enables WPA as well as RSN irrespective of sta.security.
 * Check all same-name candidates before supplying credentials, hint the first,
 * and check the associated BSS again before publishing JOINED. */
static xiaotai_err_t select_secure_ap(wifi_sta_config_t *sta, xiaotai_net_loss_t *loss)
{
    wifi_scan_config_t query = {0};
    memcpy(query.ssid, sta->ssid, sizeof query.ssid);
    xiaotai_err_t err = reserve_scan(0);
    if (err != XIAOTAI_OK) return err;
    int rc = ipc_probe(bk_wifi_scan_start(&query), "join_scan");
    const int64_t deadline = xiaotai_time_us() + 4000000;
    for (;;) {
        const bool expired = xiaotai_time_us() >= deadline;
        xiaotai_critical_enter(&wifi.lock);
        const bool pending = wifi.checking;
        if (rc != BK_OK || expired) {
            wifi.checking = false;
            if (pending && rc == BK_OK) wifi.flow.scan_canceling = true;
        }
        xiaotai_critical_exit(&wifi.lock);
        if (rc != BK_OK) return XIAOTAI_FAIL;
        if (!pending) break;
        if (expired) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(10);
    }
    wifi_scan_result_t list = {0};
    rc = ipc_probe(bk_wifi_scan_get_result(&list), "join_scan_result");
    *loss = XIAOTAI_NET_LOSS_NOT_FOUND;
    /* Some builds ignore the BSSID hint. Reject ambiguous same-name
     * networks when any candidate would permit a downgrade. */
    for (int i = 0; rc == BK_OK && list.aps && i < list.ap_num; ++i) {
        const wifi_scan_ap_info_t *ap = &list.aps[i];
        if (strncmp(ap->ssid, sta->ssid, sizeof ap->ssid)) continue;
        if (!secure_mode(ap->security)) {
            *loss = XIAOTAI_NET_LOSS_SECURITY;
            break;
        }
        if (*loss == XIAOTAI_NET_LOSS_UNKNOWN) {
            memset(sta->bssid, 0, sizeof sta->bssid);
            continue;
        }
        sta->security = ap->security;
        memcpy(sta->bssid, ap->bssid, sizeof sta->bssid);
        *loss = XIAOTAI_NET_LOSS_UNKNOWN;
    }
    if (list.aps) bk_wifi_scan_free_result(&list);
    return rc == BK_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static xiaotai_err_t join(void *self, uint32_t token, const xiaotai_net_credentials_t *creds, uint32_t flags)
{
    (void)self;
    if (!token || !creds || !creds->ssid[0] || !memchr(creds->ssid, 0, sizeof creds->ssid) ||
        !memchr(creds->password, 0, sizeof creds->password))
        return XIAOTAI_ERR_INVALID_ARG;
    wifi_sta_config_t sta = {0};
    memcpy(sta.ssid, creds->ssid, sizeof creds->ssid);
    memcpy(sta.password, creds->password, sizeof creds->password);
    sta.security = WIFI_SECURITY_AUTO;
    const bool strict = (flags & XIAOTAI_NET_JOIN_REQUIRE_WPA2) && sta.password[0];
    if (strict) {
        xiaotai_net_loss_t loss;
        xiaotai_err_t err = select_secure_ap(&sta, &loss);
        if (err != XIAOTAI_OK) return err;
        if (loss != XIAOTAI_NET_LOSS_UNKNOWN) {
            publish(&(xiaotai_net_driver_event_t){.kind = XIAOTAI_NET_DRIVER_LOST, .token = token, .loss = loss});
            return XIAOTAI_OK;
        }
    }
    sta.is_not_support_auto_fci = strict || !wifi.config.driver_storage;
    sta.auto_reconnect_count = 1;
    sta.disable_auto_reconnect_after_disconnect = true;
    int rc = ipc_probe(bk_wifi_sta_set_config(&sta), "sta_config");
    if (rc == BK_OK) {
        xiaotai_critical_enter(&wifi.lock);
        wifi.flow.join = token;
        wifi.strict = strict;
        memcpy(wifi.ssid, sta.ssid, sizeof wifi.ssid);
        xiaotai_critical_exit(&wifi.lock);
        rc = bk_wifi_sta_start();
        if (rc != BK_OK) {
            xiaotai_critical_enter(&wifi.lock);
            wifi.flow.join = 0;
            xiaotai_critical_exit(&wifi.lock);
        }
    }
    if (rc == BK_ERR_WIFI_NOT_INIT || rc == BK_ERR_WIFI_STA_NOT_STARTED)
        return XIAOTAI_ERR_INVALID_STATE;
    return rc == BK_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static bool unavailable(xiaotai_err_t err) { return err == XIAOTAI_ERR_INVALID_STATE; }

static xiaotai_err_t leave(void *self)
{
    (void)self;
    xiaotai_critical_enter(&wifi.lock);
    uint32_t token = wifi.flow.join;
    bool pending = wifi.flow.leaving;
    wifi.flow.leaving = token != 0;
    xiaotai_critical_exit(&wifi.lock);
    if (!token)
        return XIAOTAI_ERR_INVALID_STATE;
    if (pending)
        return XIAOTAI_OK;
    int rc = bk_wifi_sta_stop();
    /* stop is synchronous even when an unassociated STA emits no event.
     * A synchronous callback may already have consumed the same token. */
    xiaotai_net_driver_event_t event;
    const bool stopped = rc == BK_OK || rc == BK_ERR_WIFI_STA_NOT_STARTED;
    xiaotai_critical_enter(&wifi.lock);
    bool send = stopped && wifi.flow.join == token &&
                net_wifi_flow_lost(&wifi.flow, XIAOTAI_NET_LOSS_REQUESTED, rc, &event);
    if (!stopped && wifi.flow.join == token) wifi.flow.leaving = false;
    xiaotai_critical_exit(&wifi.lock);
    if (send) publish(&event);
    return stopped ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static xiaotai_err_t scan(void *self, uint32_t token)
{
    (void)self;
    if (!token)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = reserve_scan(token);
    if (err != XIAOTAI_OK) return err;
    if (ipc_reply(bk_wifi_scan_start(NULL)) == BK_OK)
        return XIAOTAI_OK;
    xiaotai_critical_enter(&wifi.lock);
    wifi.flow.scan = 0;
    xiaotai_critical_exit(&wifi.lock);
    return XIAOTAI_FAIL;
}

static xiaotai_err_t scan_cancel(void *self)
{
    (void)self;
    xiaotai_critical_enter(&wifi.lock);
    bool discard = wifi.flow.scan_result;
    wifi.flow.scan_result = false;
    /* A physical scan_stop also disconnects STA. Drain the outstanding
     * completion before admitting a new token instead. */
    if (wifi.flow.scan) {
        wifi.flow.scan_canceling = true;
        wifi.flow.scan = 0;
    }
    xiaotai_critical_exit(&wifi.lock);
    if (discard)
        discard_scan();
    return XIAOTAI_OK;
}

static xiaotai_net_security_t security(wifi_security_t mode)
{
    switch (mode) {
    case WIFI_SECURITY_NONE:
        return XIAOTAI_NET_SECURITY_OPEN;
    case WIFI_SECURITY_WEP:
        return XIAOTAI_NET_SECURITY_WEP;
    case WIFI_SECURITY_WPA_TKIP:
    case WIFI_SECURITY_WPA_AES:
    case WIFI_SECURITY_WPA_MIXED:
        return XIAOTAI_NET_SECURITY_WPA;
    case WIFI_SECURITY_WPA2_TKIP:
    case WIFI_SECURITY_WPA2_AES:
    case WIFI_SECURITY_WPA2_MIXED:
        return XIAOTAI_NET_SECURITY_WPA2;
    case WIFI_SECURITY_WPA3_SAE:
        return XIAOTAI_NET_SECURITY_WPA3;
    case WIFI_SECURITY_WPA3_WPA2_MIXED:
        return XIAOTAI_NET_SECURITY_WPA2_WPA3;
    case WIFI_SECURITY_EAP:
        return XIAOTAI_NET_SECURITY_ENTERPRISE;
    default:
        return XIAOTAI_NET_SECURITY_OTHER;
    }
}

static xiaotai_err_t scan_read(void *self, xiaotai_net_scan_record_t *records, size_t capacity, size_t *count,
                               bool *truncated)
{
    (void)self;
    if ((!records && capacity) || !count || !truncated)
        return XIAOTAI_ERR_INVALID_ARG;
    *count = 0;
    *truncated = false;
    xiaotai_critical_enter(&wifi.lock);
    bool ready = wifi.flow.scan_result;
    wifi.flow.scan_result = false;
    xiaotai_critical_exit(&wifi.lock);
    if (!ready)
        return XIAOTAI_ERR_INVALID_STATE;
    wifi_scan_result_t list = {0};
    int rc = ipc_reply(bk_wifi_scan_get_result(&list));
    if (rc == BK_OK && list.aps) {
        for (int i = 0; i < list.ap_num; ++i) {
            const wifi_scan_ap_info_t *ap = &list.aps[i];
            size_t n = strnlen(ap->ssid, sizeof ap->ssid);
            if (!n || n > XIAOTAI_NET_SSID_MAX)
                continue;
            if (*count == capacity) {
                *truncated = true;
                break;
            }
            xiaotai_net_scan_record_t *r = &records[(*count)++];
            *r = (xiaotai_net_scan_record_t){
                .channel = ap->channel, .security = security(ap->security), .signal_dbm = ap->rssi};
            memcpy(r->ssid, ap->ssid, n);
        }
    }
    if (list.aps)
        bk_wifi_scan_free_result(&list);
    return rc == BK_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static xiaotai_err_t ap_stop(void *self)
{
    (void)self;
    if (!wifi.ap)
        return XIAOTAI_OK;
    int rc = bk_wifi_ap_stop();
    if (rc != BK_OK && rc != BK_ERR_WIFI_AP_NOT_STARTED)
        return XIAOTAI_FAIL;
    wifi.ap = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t ap_start(void *self, const xiaotai_net_ap_config_t *config)
{
    if (!config || !config->ipv4 || !config->ssid[0] || !memchr(config->ssid, 0, sizeof config->ssid) ||
        !memchr(config->password, 0, sizeof config->password))
        return XIAOTAI_ERR_INVALID_ARG;
    const uint8_t *b = (const uint8_t *)&config->ipv4;
    netif_ip4_config_t ip = {.mask = "255.255.255.0"};
    snprintf(ip.ip, sizeof ip.ip, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    memcpy(ip.gateway, ip.ip, sizeof ip.ip);
    memcpy(ip.dns, ip.ip, sizeof ip.ip);
    wifi_ap_config_t ap = WIFI_DEFAULT_AP_CONFIG();
    memcpy(ap.ssid, config->ssid, sizeof config->ssid);
    memcpy(ap.password, config->password, sizeof config->password);
    ap.channel = config->channel;
    ap.max_con = config->max_clients;
    ap.disable_dns_server = 1;
    if (!ap.password[0])
        ap.security = WIFI_SECURITY_NONE;
    if (bk_netif_set_ip4_config(NETIF_IF_AP, &ip) != BK_OK || ipc_reply(bk_wifi_ap_set_config(&ap)) != BK_OK)
        return XIAOTAI_FAIL;
    wifi.ap = true;
    if (ipc_reply(bk_wifi_ap_start()) == BK_OK)
        return XIAOTAI_OK;
    (void)ap_stop(self);
    return XIAOTAI_FAIL;
}

static xiaotai_err_t read_signal(int8_t *dbm, bool monitor)
{
    if (!dbm)
        return XIAOTAI_ERR_INVALID_ARG;
    const int64_t now = xiaotai_time_us();
    xiaotai_critical_enter(&wifi.lock);
    bool skip = wifi.restart_requested || now < wifi.probe_after;
    xiaotai_critical_exit(&wifi.lock);
    if (skip) return XIAOTAI_ERR_INVALID_STATE;
    wifi_link_status_t link = {0};
    int rc = bk_wifi_sta_get_link_status(&link);
    if (monitor) ipc_probe(rc, "link_status_0x314");
    else ipc_reply(rc);
    if (rc != BK_OK ||
        (link.state != WIFI_LINKSTATE_STA_CONNECTED && link.state != WIFI_LINKSTATE_STA_GOT_IP))
        return XIAOTAI_ERR_INVALID_STATE;
    *dbm = (int8_t)link.rssi;
    return XIAOTAI_OK;
}

static xiaotai_err_t station_signal(void *self, int8_t *dbm)
{
    (void)self;
    return read_signal(dbm, true);
}

static xiaotai_err_t mac(void *self, uint8_t address[6])
{
    (void)self;
    if (!address)
        return XIAOTAI_ERR_INVALID_ARG;
    return ipc_reply(bk_wifi_sta_get_mac(address)) == BK_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static void report(void *self, const xiaotai_reply_t *out)
{
    (void)self;
    if (!out || !out->write)
        return;
    int8_t dbm;
    char line[48];
    if (read_signal(&dbm, false) == XIAOTAI_OK)
        snprintf(line, sizeof line, "wifi signal=%d dBm", dbm);
    else
        snprintf(line, sizeof line, "wifi disconnected");
    out->write(out->ctx, line);
}

void net_platform_register_drivers(void)
{
    static const xiaotai_net_driver_t driver = {.kind = XIAOTAI_NETWORK_WIFI,
                                                .name = "wifi",
                                                .self = &wifi,
                                                .capabilities =
                                                    XIAOTAI_NET_DRIVER_CREDENTIALS | XIAOTAI_NET_DRIVER_SCAN |
                                                    XIAOTAI_NET_DRIVER_SIGNAL | XIAOTAI_NET_DRIVER_ACCESS_POINT,
                                                .start = start,
                                                .join = join,
                                                .join_radio_unavailable = unavailable,
                                                .leave = leave,
                                                .scan = scan,
                                                .scan_cancel = scan_cancel,
                                                .scan_read = scan_read,
                                                .ap_start = ap_start,
                                                .ap_stop = ap_stop,
                                                .signal = station_signal,
                                                .mac = mac,
                                                .report = report};
    (void)xiaotai_net_driver_register(&driver);
}
