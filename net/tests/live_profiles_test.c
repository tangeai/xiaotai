// SPDX-License-Identifier: MIT
/* Existing network cache APIs are fixtures here. No radio or filesystem. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "live_network.h"
#include "internal.h"
#include "xiaotai/ui_contract.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static xiaotai_net_profiles_t cached;
static xiaotai_net_status_t status;
static xiaotai_net_network_t row;
static xiaotai_err_t read_result, submit_result;
static unsigned reads, retry_calls, submits, change_at;
static xiaotai_net_profile_request_t last;

xiaotai_err_t xiaotai_net_profiles(xiaotai_net_profiles_t *out)
{
    *out = cached;
    if (++reads == change_at) ++out->revision;
    return XIAOTAI_OK;
}
xiaotai_err_t net_snapshot_try_read(xiaotai_net_status_t *out, xiaotai_net_provision_status_t *provision)
{
    if (read_result) return read_result;
    *out = status;
    memset(provision, 0x3c, sizeof(*provision));
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_net_profile_row(uint64_t revision, uint16_t index, xiaotai_net_network_t *out, bool *rejected)
{
    if (revision != cached.revision) return XIAOTAI_ERR_INVALID_STATE;
    if (index >= cached.count) return XIAOTAI_ERR_NOT_FOUND;
    *out = row;
    *rejected = row.saved;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_net_profile_submit(const xiaotai_net_profile_request_t *r)
{
    ++submits;
    last = *r;
    return submit_result;
}
xiaotai_err_t xiaotai_net_retry(void)
{
    ++retry_calls;
    return XIAOTAI_ERR_BUSY;
}

static void read_station(void)
{
    cached = (xiaotai_net_profiles_t){.revision = 41,
                                      .scan_sequence = 23,
                                      .connect_sequence = 29,
                                      .forget_sequence = 31,
                                      .rejected_sequence = 7,
                                      .current = "同名",
                                      .current_security = XIAOTAI_NET_SECURITY_WPA2,
                                      .candidate_security = XIAOTAI_NET_SECURITY_OTHER,
                                      .count = 1,
                                      .connect_error = XIAOTAI_ERR_TIMEOUT};
    status = (xiaotai_net_status_t){.state = XIAOTAI_NET_UP,
                                    .signal_valid = true,
                                    .signal_dbm = -59,
                                    .channel = 3,
                                    .mac_valid = true,
                                    .mac = {2, 0x1a, 2, 3, 4, 0xff}};
    const uint8_t address[] = {192, 0, 2, 1};
    memcpy(&status.ipv4, address, 4);
    xiaotai_ui_wifi_view_t wifi;
    xiaotai_ui_network_view_t link;
    assert(xiaotai_net_live_profiles(NULL, &link) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_net_live_profiles(&wifi, NULL) == XIAOTAI_ERR_INVALID_ARG);
    memset(&wifi, 0x4b, sizeof(wifi));
    memset(&link, 0x5c, sizeof(link));
    unsigned char before[sizeof(wifi)], old_link[sizeof(link)];
    memcpy(before, &wifi, sizeof(wifi));
    memcpy(old_link, &link, sizeof(link));
    read_result = XIAOTAI_ERR_BUSY;
    assert(xiaotai_net_live_profiles(&wifi, &link) == XIAOTAI_ERR_BUSY);
    read_result = XIAOTAI_OK;
    change_at = reads + 2;
    assert(xiaotai_net_live_profiles(&wifi, &link) == XIAOTAI_ERR_BUSY);
    cached.revision = 0;
    assert(xiaotai_net_live_profiles(&wifi, &link) == XIAOTAI_ERR_INVALID_STATE);
    cached.revision = 41;
    cached.candidate_security = (xiaotai_net_security_t)255;
    assert(xiaotai_net_live_profiles(&wifi, &link) == XIAOTAI_ERR_INVALID_RESPONSE);
    cached.candidate_security = XIAOTAI_NET_SECURITY_OTHER;
    memset(cached.candidate, 'a', sizeof(cached.candidate));
    assert(xiaotai_net_live_profiles(&wifi, &link) == XIAOTAI_ERR_INVALID_RESPONSE);
    memset(cached.candidate, 0, sizeof(cached.candidate));
    assert(!memcmp(before, &wifi, sizeof(wifi)) && !memcmp(old_link, &link, sizeof(link)));
    assert(!xiaotai_net_live_profiles(&wifi, &link));
    assert(wifi.list_revision == 41 && wifi.count == 1 && wifi.scan_sequence == 23 && wifi.connect_sequence == 29);
    assert(wifi.current_security == XIAOTAI_UI_WIFI_WPA2_PSK && wifi.candidate_security == XIAOTAI_UI_WIFI_OTHER);
    assert(wifi.connect_error == XIAOTAI_ERR_TIMEOUT && wifi.forget_sequence == 31 && wifi.rejected_sequence == 7);
    assert(!wifi.submission_error && !link.service_host[0] && !link.signal_bars && !link.cloud_connected &&
           !link.time_synced);
    assert(!strcmp(link.ssid, "同名") && link.connected && link.rssi_dbm == -59 && link.channel == 3);
    assert(link.has_ipv4 && !strcmp(link.ipv4, "192.0.2.1") && !strcmp(link.mac, "02:1A:02:03:04:FF"));
    status.state = XIAOTAI_NET_HELD;
    assert(!xiaotai_net_live_profiles(&wifi, &link));
    assert(!link.connected && !link.ssid[0] && !link.ipv4[0] && !link.rssi_dbm && !link.channel);
    assert(wifi.current_security == XIAOTAI_UI_WIFI_OTHER);
}
static void read_row(void)
{
    row = (xiaotai_net_network_t){.ssid = "同名", .security = XIAOTAI_NET_SECURITY_ENTERPRISE, .saved = true};
    xiaotai_ui_wifi_row_t item = {.ssid = "unchanged"};
    assert(xiaotai_net_live_profile_row(0, 0, &item) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_net_live_profile_row(41, 0, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_net_live_profile_row(43, 0, &item) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_net_live_profile_row(41, 1, &item) == XIAOTAI_ERR_NOT_FOUND);
    assert(!strcmp(item.ssid, "unchanged"));
    assert(!xiaotai_net_live_profile_row(41, 0, &item));
    assert(!strcmp(item.ssid, "同名") && item.security == XIAOTAI_UI_WIFI_ENTERPRISE);
    assert(!item.supported && item.saved == 2 && item.rssi_dbm == -127);
    row.security = (xiaotai_net_security_t)255;
    assert(xiaotai_net_live_profile_row(41, 0, &item) == XIAOTAI_ERR_INVALID_RESPONSE);
    row.security = XIAOTAI_NET_SECURITY_ENTERPRISE;
    memset(row.ssid, 'a', sizeof(row.ssid));
    assert(xiaotai_net_live_profile_row(41, 0, &item) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(!strcmp(item.ssid, "同名"));
}
static void control(void)
{
    assert(xiaotai_net_live_retry() == XIAOTAI_ERR_BUSY && retry_calls == 1);
    xiaotai_ui_wifi_profile_t p = {.ssid = "same", .security = XIAOTAI_UI_WIFI_WPA2_PSK, .password = "12345678"};
    assert(xiaotai_net_live_profile_submit(0, 0, &p) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_net_live_profile_submit(1, 0, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_net_live_profile_submit(0, XIAOTAI_UI_WIFI_JOIN, &p) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_net_live_profile_submit(41, 99, &p) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_net_live_profile_submit(41, XIAOTAI_UI_WIFI_REUSE, &p) == XIAOTAI_ERR_INVALID_ARG);
    assert(!submits);
    assert(!xiaotai_net_live_profile_submit(0, 0, NULL));
    assert(last.op == XIAOTAI_NET_PROFILE_SCAN && !last.revision && !last.credentials.password[0]);
    p.hidden = 1;
    p.password[9] = '!';
    p.ssid[5] = '!';
    assert(!xiaotai_net_live_profile_submit(0, XIAOTAI_UI_WIFI_JOIN, &p));
    assert(last.op == XIAOTAI_NET_PROFILE_CONNECT && last.hidden && last.security == XIAOTAI_NET_SECURITY_WPA2);
    assert(!strcmp(last.credentials.ssid, "same") && !last.credentials.ssid[5]);
    assert(!strcmp(last.credentials.password, "12345678") && !last.credentials.password[9]);
    memset(p.password, 'x', sizeof(p.password));
    assert(xiaotai_net_live_profile_submit(41, XIAOTAI_UI_WIFI_JOIN, &p) == XIAOTAI_ERR_INVALID_ARG);
    assert(submits == 2);
    p.password[0] = 0;
    p.hidden = 0;
    submit_result = XIAOTAI_ERR_INVALID_STATE;
    assert(xiaotai_net_live_profile_submit(41, XIAOTAI_UI_WIFI_REUSE, &p) == XIAOTAI_ERR_INVALID_STATE);
    assert(last.op == XIAOTAI_NET_PROFILE_REUSE && last.revision == 41 && !last.credentials.password[1]);
    p.confirm_current = 1;
    submit_result = XIAOTAI_ERR_BUSY;
    assert(xiaotai_net_live_profile_submit(41, XIAOTAI_UI_WIFI_FORGET, &p) == XIAOTAI_ERR_BUSY);
    assert(last.op == XIAOTAI_NET_PROFILE_FORGET && last.allow_current && submits == 4);
}
int main(void)
{
    read_station();
    read_row();
    control();
    puts("PASS: live profiles, stale selection, raw link fields and temporary copies");
    return 0;
}
