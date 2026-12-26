// SPDX-License-Identifier: MIT
/* Optional live network provider. Read the station cache and the network
 * engine without holding either one's lock across the other call. */
#include "live_network.h"

/* Only a local settings UI selects the optional station profile provider. */
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "internal.h"
#include "store.h"
#include "xiaotai/ui_contract.h"

#include <stdio.h>
#include <string.h>

_Static_assert((int)XIAOTAI_NET_SECURITY_OPEN == (int)XIAOTAI_UI_WIFI_OPEN, "station security");
_Static_assert((int)XIAOTAI_NET_SECURITY_WEP == (int)XIAOTAI_UI_WIFI_WEP, "station security");
_Static_assert((int)XIAOTAI_NET_SECURITY_WPA == (int)XIAOTAI_UI_WIFI_WPA_PSK, "station security");
_Static_assert((int)XIAOTAI_NET_SECURITY_WPA2 == (int)XIAOTAI_UI_WIFI_WPA2_PSK, "station security");
_Static_assert((int)XIAOTAI_NET_SECURITY_WPA_WPA2 == (int)XIAOTAI_UI_WIFI_WPA_WPA2, "station security");
_Static_assert((int)XIAOTAI_NET_SECURITY_WPA3 == (int)XIAOTAI_UI_WIFI_WPA3, "station security");
_Static_assert((int)XIAOTAI_NET_SECURITY_WPA2_WPA3 == (int)XIAOTAI_UI_WIFI_WPA2_WPA3, "station security");
_Static_assert((int)XIAOTAI_NET_SECURITY_ENTERPRISE == (int)XIAOTAI_UI_WIFI_ENTERPRISE, "station security");
_Static_assert((int)XIAOTAI_NET_SECURITY_OTHER == (int)XIAOTAI_UI_WIFI_OTHER, "station security");

_Static_assert(sizeof(((xiaotai_ui_wifi_profile_t *)0)->ssid) == XIAOTAI_NET_SSID_MAX + 1U, "SSID capacity");
_Static_assert(sizeof(((xiaotai_ui_wifi_profile_t *)0)->password) == XIAOTAI_NET_PASSWORD_MAX + 1U, "key capacity");

/* Do not truncate a network name into a different identity or copy the
 * bytes following the terminator into a worker request or public view. */
static bool copy_field(char *dst, size_t size, const char *src, size_t max)
{
    const char *end = memchr(src, 0, max);
    if (!end || (size_t)(end - src) >= size) return false;
    memcpy(dst, src, (size_t)(end - src) + 1);
    return true;
}
#define COPY_FIELD(dst, src) copy_field((dst), sizeof(dst), (src), sizeof(src))

xiaotai_err_t xiaotai_net_live_retry(void)
{
    return xiaotai_net_retry();
}

xiaotai_err_t xiaotai_net_live_profile_submit(uint64_t revision, uint32_t value, const xiaotai_ui_wifi_profile_t *p)
{
    xiaotai_net_profile_request_t in = {.op = XIAOTAI_NET_PROFILE_SCAN};
    if (!value) {
        if (revision || p) return XIAOTAI_ERR_INVALID_ARG;
        return xiaotai_net_profile_submit(&in);
    }
    if (!p || p->security > XIAOTAI_UI_WIFI_OTHER || p->hidden > 1 || p->confirm_current > 1 ||
        (!revision && !p->hidden) || !p->ssid[0])
        return XIAOTAI_ERR_INVALID_ARG;
    if (value != XIAOTAI_UI_WIFI_FORGET && p->confirm_current) return XIAOTAI_ERR_INVALID_ARG;
    if (value != XIAOTAI_UI_WIFI_JOIN && (p->hidden || p->password[0])) return XIAOTAI_ERR_INVALID_ARG;
    switch (value) {
    case XIAOTAI_UI_WIFI_JOIN:
        in.op = XIAOTAI_NET_PROFILE_CONNECT;
        break;
    case XIAOTAI_UI_WIFI_REUSE:
        in.op = XIAOTAI_NET_PROFILE_REUSE;
        break;
    case XIAOTAI_UI_WIFI_FORGET:
        in.op = XIAOTAI_NET_PROFILE_FORGET;
        break;
    default:
        return XIAOTAI_ERR_INVALID_ARG;
    }
    in.revision = revision;
    in.security = (xiaotai_net_security_t)p->security;
    in.hidden = p->hidden;
    in.allow_current = p->confirm_current;
    xiaotai_err_t result = XIAOTAI_ERR_INVALID_ARG;
    if (COPY_FIELD(in.credentials.ssid, p->ssid) && COPY_FIELD(in.credentials.password, p->password))
        result = xiaotai_net_profile_submit(&in);
    net_store_wipe(&in, sizeof(in));
    return result;
}

xiaotai_err_t xiaotai_net_live_profiles(xiaotai_ui_wifi_view_t *profiles, xiaotai_ui_network_view_t *link)
{
    if (!profiles || !link) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_net_profiles_t p = {0}, after = {0};
    xiaotai_err_t rc = xiaotai_net_profiles(&p);
    if (rc) return rc;
    xiaotai_net_status_t s;
    xiaotai_net_provision_status_t provision;
    rc = net_snapshot_try_read(&s, &provision);
    net_store_wipe(&provision, sizeof(provision));
    if (rc) return rc;
    rc = xiaotai_net_profiles(&after);
    if (rc) return rc;
    if (p.revision != after.revision) return XIAOTAI_ERR_BUSY;
    if (!p.revision) return XIAOTAI_ERR_INVALID_STATE;
    if ((unsigned)p.current_security > XIAOTAI_NET_SECURITY_OTHER ||
        (unsigned)p.candidate_security > XIAOTAI_NET_SECURITY_OTHER)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    const bool up = s.state == XIAOTAI_NET_UP;
    xiaotai_ui_wifi_view_t wifi = {
        .scan_sequence = p.scan_sequence,
        .scan_error = p.scan_error,
        .connect_sequence = p.connect_sequence,
        .connect_error = p.connect_error,
        .candidate_security = (uint8_t)p.candidate_security,
        .list_revision = p.revision,
        .forget_sequence = p.forget_sequence,
        .rejected_sequence = p.rejected_sequence,
        .forget_error = p.forget_error,
        .count = p.count,
        .scanning = p.scanning,
        .connecting = p.connecting,
        .automatic = p.automatic,
        .current_security = up ? (uint8_t)p.current_security : XIAOTAI_UI_WIFI_OTHER,
    };
    if (!COPY_FIELD(wifi.candidate, p.candidate)) return XIAOTAI_ERR_INVALID_RESPONSE;
    xiaotai_ui_network_view_t local = {.connected = up,
                                       .has_ipv4 = up && s.ipv4,
                                       .channel = up ? s.channel : 0,
                                       .rssi_dbm = up && s.signal_valid ? s.signal_dbm : 0};
    if (up) {
        if (!(p.current[0] ? COPY_FIELD(local.ssid, p.current) : COPY_FIELD(local.ssid, s.ssid)))
            return XIAOTAI_ERR_INVALID_RESPONSE;
        if (local.has_ipv4) {
            const uint8_t *ip = (const uint8_t *)&s.ipv4;
            snprintf(local.ipv4, sizeof(local.ipv4), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
        }
    }
    if (s.mac_valid)
        snprintf(local.mac, sizeof(local.mac), "%02X:%02X:%02X:%02X:%02X:%02X", s.mac[0], s.mac[1], s.mac[2],
                 s.mac[3], s.mac[4], s.mac[5]);
    *profiles = wifi;
    *link = local;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_profile_row(uint64_t revision, uint16_t index, xiaotai_ui_wifi_row_t *out)
{
    if (!revision || !out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_net_network_t ap;
    bool rejected;
    xiaotai_err_t err = xiaotai_net_profile_row(revision, index, &ap, &rejected);
    if (err) return err;
    if ((unsigned)ap.security > XIAOTAI_NET_SECURITY_OTHER || (rejected && !ap.saved))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    xiaotai_ui_wifi_row_t row = {.security = (uint8_t)ap.security,
                                 .supported = ap.supported,
                                 .saved = rejected ? 2 : ap.saved,
                                 .rssi_dbm = ap.signal_valid ? ap.signal_dbm : -127};
    if (!ap.ssid[0] || !COPY_FIELD(row.ssid, ap.ssid)) return XIAOTAI_ERR_INVALID_RESPONSE;
    *out = row;
    return XIAOTAI_OK;
}
#endif /* XIAOTAI_LIVE_LOCAL_UI */
