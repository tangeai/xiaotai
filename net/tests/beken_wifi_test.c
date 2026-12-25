// SPDX-License-Identifier: MIT
#include "net_platform.h"
#include "xiaotai/net_driver.h"
#include "beken_sdk.h"

void wifi_netif_call_status_cb_when_sta_dhcp_timeout(void);
void wifi_netif_notify_sta_disconnect(void);

event_cb_t callbacks[4];
unsigned released_lists, dns_depth, dns_locks, starts, stops;
int scanned = WIFI_SECURITY_WPA2_AES, negotiated = WIFI_SECURITY_WPA2_AES, link_state;
bool stop_callback, silent_scan, query_failed;
unsigned scan_stops;
int second_security;
ip_addr_t servers[2];
static const xiaotai_net_driver_t *driver;
static xiaotai_net_driver_event_t last;
static unsigned emitted;

xiaotai_err_t xiaotai_net_driver_register(const xiaotai_net_driver_t *d)
{
    driver = d;
    return XIAOTAI_OK;
}

static void emit(void *ctx, const xiaotai_net_driver_event_t *e)
{
    (void)ctx;
    last = *e;
    ++emitted;
}

int main(void)
{
    net_platform_register_drivers();
    const xiaotai_net_driver_t *d = driver;
    assert(d && d->kind == XIAOTAI_NETWORK_WIFI);
    void *w = d->self;
    xiaotai_network_t part = {0};
    xiaotai_net_driver_start_t config = {
        .emit = emit, .fallback_dns = "10.1.1.1", .fallback_dns_rule = XIAOTAI_NET_DNS_FALLBACK_SLOT_EMPTY};
    assert(d->start(w, &part, &config) == XIAOTAI_OK);
    assert(d->scan(w, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(d->scan(w, 11) == XIAOTAI_OK);
    assert(d->scan_cancel(w) == XIAOTAI_OK);
    callbacks[EVENT_WIFI_SCAN_DONE](NULL, EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE, NULL);
    assert(!emitted && released_lists == 1);
    assert(d->scan(w, 12) == XIAOTAI_OK);
    callbacks[EVENT_WIFI_SCAN_DONE](NULL, EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE, NULL);
    assert(last.token == 12 && last.kind == XIAOTAI_NET_DRIVER_SCAN_DONE);
    xiaotai_net_scan_record_t record;
    size_t count;
    bool truncated;
    assert(d->scan_read(w, &record, 1, &count, &truncated) == XIAOTAI_OK);
    assert(count == 1 && truncated && !strcmp(record.ssid, "one") && record.security == XIAOTAI_NET_SECURITY_WPA2);
    assert(released_lists == 2 && d->scan_read(w, &record, 1, &count, &truncated) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_net_credentials_t creds = {.ssid = "one"};
    assert(d->join(w, 0, &creds, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(d->join(w, 25, &creds, 0) == XIAOTAI_OK);
    wifi_event_sta_connected_t ap = {.ssid = "one"};
    callbacks[EVENT_WIFI_STA_CONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_CONNECTED, &ap);
    assert(last.kind == XIAOTAI_NET_DRIVER_JOINED && last.token == 25 && !strcmp(last.ssid, "one"));
    netif_event_got_ip4_t got = {.netif_if = NETIF_IF_STA};
    callbacks[EVENT_NETIF_GOT_IP4](NULL, EVENT_MOD_NETIF, EVENT_NETIF_GOT_IP4, &got);
    assert(last.kind == XIAOTAI_NET_DRIVER_ADDRESS && last.ipv4 == inet_addr("10.0.0.2"));
    assert(servers[1] == inet_addr(config.fallback_dns));
    assert(!dns_depth && dns_locks == 1);
    assert(d->leave(w) == XIAOTAI_OK);
    assert(emitted == 4 && last.token == 25 && last.loss == XIAOTAI_NET_LOSS_REQUESTED);
    assert(d->leave(w) == XIAOTAI_ERR_INVALID_STATE);
    callbacks[EVENT_WIFI_STA_DISCONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, NULL);
    assert(last.kind == XIAOTAI_NET_DRIVER_LOST && last.token == 25 && last.loss == XIAOTAI_NET_LOSS_REQUESTED);
    callbacks[EVENT_WIFI_STA_DISCONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, NULL);
    assert(emitted == 4);
    assert(d->join(w, 26, &creds, 0) == XIAOTAI_OK);
    wifi_event_sta_disconnected_t stale = {.disconnect_reason = WIFI_REASON_DISCONNECT_BY_APP, .local_generated = true};
    callbacks[EVENT_WIFI_STA_DISCONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, &stale);
    callbacks[EVENT_WIFI_STA_DISCONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, NULL);
    stale.disconnect_reason = WIFI_REASON_BEACON_LOST;
    stale.local_generated = false;
    callbacks[EVENT_WIFI_STA_DISCONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, &stale);
    assert(emitted == 4);
    wifi_netif_call_status_cb_when_sta_dhcp_timeout();
    wifi_netif_notify_sta_disconnect();
    assert(emitted == 5 && last.token == 26 && last.loss == XIAOTAI_NET_LOSS_ADDRESS);
    xiaotai_net_ap_config_t setup = {.ssid = "setup", .ipv4 = inet_addr("192.168.4.1")};
    assert(d->ap_start(w, &setup) == XIAOTAI_OK && d->ap_stop(w) == XIAOTAI_OK);
    strcpy(creds.password, "test-password");
    const int weak[] = {WIFI_SECURITY_NONE, WIFI_SECURITY_WEP, WIFI_SECURITY_WPA_TKIP,
                        WIFI_SECURITY_WPA_AES, WIFI_SECURITY_WPA_MIXED, WIFI_SECURITY_WPA2_TKIP,
                        WIFI_SECURITY_EAP, WIFI_SECURITY_OWE, WIFI_SECURITY_AUTO};
    unsigned before = starts;
    for (unsigned i = 0; i < sizeof weak / sizeof weak[0]; ++i) {
        scanned = weak[i];
        assert(d->join(w, 40 + i, &creds, XIAOTAI_NET_JOIN_REQUIRE_WPA2) == XIAOTAI_OK);
        assert(starts == before && last.kind == XIAOTAI_NET_DRIVER_LOST &&
               last.token == 40 + i && last.loss == XIAOTAI_NET_LOSS_SECURITY);
    }
    const int allowed[] = {WIFI_SECURITY_WPA2_AES, WIFI_SECURITY_WPA2_MIXED,
                           WIFI_SECURITY_WPA3_SAE, WIFI_SECURITY_WPA3_WPA2_MIXED};
    for (unsigned i = 0; i < sizeof allowed / sizeof allowed[0]; ++i) {
        scanned = negotiated = allowed[i];
        assert(d->join(w, 60 + i, &creds, XIAOTAI_NET_JOIN_REQUIRE_WPA2) == XIAOTAI_OK);
        callbacks[EVENT_WIFI_STA_CONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_CONNECTED, &ap);
        assert(last.token == 60 + i && last.kind == XIAOTAI_NET_DRIVER_JOINED);
        stop_callback = true;
        unsigned prior = emitted;
        assert(d->leave(w) == XIAOTAI_OK && emitted == prior + 1 && last.loss == XIAOTAI_NET_LOSS_REQUESTED);
        stop_callback = false;
    }
    scanned = WIFI_SECURITY_WPA3_WPA2_MIXED;
    assert(d->scan(w, 68) == XIAOTAI_OK);
    callbacks[EVENT_WIFI_SCAN_DONE](NULL, EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE, NULL);
    assert(d->scan_read(w, &record, 1, &count, &truncated) == XIAOTAI_OK);
    assert(count == 1 && record.security == XIAOTAI_NET_SECURITY_WPA2_WPA3);
    scanned = WIFI_SECURITY_WPA2_MIXED;
    assert(d->scan(w, 69) == XIAOTAI_OK);
    callbacks[EVENT_WIFI_SCAN_DONE](NULL, EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE, NULL);
    assert(d->scan_read(w, &record, 1, &count, &truncated) == XIAOTAI_OK);
    assert(count == 1 && record.security == XIAOTAI_NET_SECURITY_WPA2);
    scanned = WIFI_SECURITY_WPA3_WPA2_MIXED;
    negotiated = WIFI_SECURITY_WPA_TKIP;
    const unsigned prior = emitted, old_stops = stops;
    assert(d->join(w, 70, &creds, XIAOTAI_NET_JOIN_REQUIRE_WPA2) == XIAOTAI_OK);
    callbacks[EVENT_WIFI_STA_CONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_CONNECTED, &ap);
    assert(last.token == 70 && last.loss == XIAOTAI_NET_LOSS_SECURITY && stops == old_stops + 1);
    callbacks[EVENT_NETIF_GOT_IP4](NULL, EVENT_MOD_NETIF, EVENT_NETIF_GOT_IP4, &got);
    assert(emitted == prior + 1);
    assert(d->join(w, 71, &creds, 0) == XIAOTAI_OK);
    link_state = WIFI_LINKSTATE_STA_DISCONNECTED;
    callbacks[EVENT_WIFI_STA_DISCONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, &stale);
    assert(last.token == 71 && last.loss == XIAOTAI_NET_LOSS_SIGNAL);
    silent_scan = true;
    assert(d->join(w, 72, &creds, XIAOTAI_NET_JOIN_REQUIRE_WPA2) == XIAOTAI_ERR_TIMEOUT);
    silent_scan = false;
    const unsigned saved = emitted;
    assert(d->scan(w, 73) == XIAOTAI_OK && scan_stops == 1);
    wifi_event_scan_done_t old = {.scan_use_time = 4000000};
    callbacks[EVENT_WIFI_SCAN_DONE](NULL, EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE, &old);
    assert(emitted == saved);
    assert(d->scan_cancel(w) == XIAOTAI_OK);
    negotiated = scanned = WIFI_SECURITY_WPA2_AES;
    assert(d->join(w, 74, &creds, XIAOTAI_NET_JOIN_REQUIRE_WPA2) == XIAOTAI_OK && scan_stops == 2);
    callbacks[EVENT_WIFI_STA_CONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_CONNECTED, &ap);
    assert(last.token == 74 && last.kind == XIAOTAI_NET_DRIVER_JOINED);
    assert(d->leave(w) == XIAOTAI_OK);

    query_failed = true;
    assert(d->join(w, 75, &creds, 0) == XIAOTAI_OK);
    callbacks[EVENT_WIFI_STA_DISCONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, &stale);
    assert(last.token != 75);
    stale.local_generated = true;
    callbacks[EVENT_WIFI_STA_CONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_CONNECTED, &ap);
    callbacks[EVENT_WIFI_STA_DISCONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, &stale);
    assert(last.token == 75 && last.kind == XIAOTAI_NET_DRIVER_LOST && last.loss == XIAOTAI_NET_LOSS_SIGNAL);
    query_failed = false;

    scanned = WIFI_SECURITY_WPA2_AES;
    negotiated = second_security = WIFI_SECURITY_WPA3_SAE;
    assert(d->join(w, 76, &creds, XIAOTAI_NET_JOIN_REQUIRE_WPA2) == XIAOTAI_OK);
    callbacks[EVENT_WIFI_STA_CONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_CONNECTED, &ap);
    assert(last.token == 76 && last.kind == XIAOTAI_NET_DRIVER_JOINED);
    assert(d->leave(w) == XIAOTAI_OK);
    scanned = WIFI_SECURITY_WPA3_WPA2_MIXED;
    negotiated = second_security = WIFI_SECURITY_WPA2_MIXED;
    assert(d->join(w, 78, &creds, XIAOTAI_NET_JOIN_REQUIRE_WPA2) == XIAOTAI_OK);
    callbacks[EVENT_WIFI_STA_CONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_CONNECTED, &ap);
    assert(last.token == 78 && last.kind == XIAOTAI_NET_DRIVER_JOINED);
    assert(d->leave(w) == XIAOTAI_OK);
    second_security = WIFI_SECURITY_WPA_TKIP;
    assert(d->join(w, 77, &creds, XIAOTAI_NET_JOIN_REQUIRE_WPA2) == XIAOTAI_OK);
    assert(last.token == 77 && last.loss == XIAOTAI_NET_LOSS_SECURITY);
    return 0;
}
