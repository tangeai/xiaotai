// SPDX-License-Identifier: MIT
#include "net_platform.h"
#include "xiaotai/net_driver.h"
#include "beken_sdk.h"

void wifi_netif_call_status_cb_when_sta_dhcp_timeout(void);
void wifi_netif_notify_sta_disconnect(void);

event_cb_t callbacks[4];
unsigned released_lists;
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
    assert(d->leave(w) == XIAOTAI_OK);
    callbacks[EVENT_WIFI_STA_DISCONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, NULL);
    assert(last.kind == XIAOTAI_NET_DRIVER_LOST && last.token == 25 && last.loss == XIAOTAI_NET_LOSS_REQUESTED);
    callbacks[EVENT_WIFI_STA_DISCONNECTED](NULL, EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, NULL);
    assert(emitted == 4);
    assert(d->join(w, 26, &creds, 0) == XIAOTAI_OK);
    wifi_netif_call_status_cb_when_sta_dhcp_timeout();
    wifi_netif_notify_sta_disconnect();
    assert(emitted == 5 && last.token == 26 && last.loss == XIAOTAI_NET_LOSS_ADDRESS);
    xiaotai_net_ap_config_t setup = {.ssid = "setup", .ipv4 = inet_addr("192.168.4.1")};
    assert(d->ap_start(w, &setup) == XIAOTAI_OK && d->ap_stop(w) == XIAOTAI_OK);
    return 0;
}
