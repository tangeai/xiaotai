// SPDX-License-Identifier: MIT
/* Convert the station service's last completed scan to a UI snapshot.
 * This is also the only point where UI security values reach the driver. */
#include "xiaotai/terminal_runtime.h"
#include "xiaotai/port/wifi.h"
#include <errno.h>
#include <string.h>

static AppWifiSecurity present(XtWifiSecurity type)
{
    switch (type) {
    case XT_WIFI_OPEN: return APP_WIFI_OPEN;
    case XT_WIFI_WPA_PSK: return APP_WIFI_WPA_PSK;
    case XT_WIFI_WPA2_PSK: return APP_WIFI_WPA2_PSK;
    default: return APP_WIFI_UNSUPPORTED;
    }
}

static XtWifiSecurity security(AppWifiSecurity type)
{
    switch (type) {
    case APP_WIFI_OPEN: return XT_WIFI_OPEN;
    case APP_WIFI_WPA_PSK: return XT_WIFI_WPA_PSK;
    case APP_WIFI_WPA2_PSK: return XT_WIFI_WPA2_PSK;
    default: return XT_WIFI_UNSUPPORTED;
    }
}

/* Reject malformed input instead of silently truncating an SSID or key. */
static bool copy_text(char *to, size_t size, const char *from, size_t limit)
{
    if (!from) return false;
    size_t n = strnlen(from, limit);
    if (n >= limit || n >= size) return false;
    memcpy(to, from, n + 1);
    return true;
}

static int snapshot(AppNetworkSnapshot *out)
{
    if (!out) return -EINVAL;
    XtNetworkSnapshot in = {0};
    int rc = xt_wifi_snapshot(&in);
    if (rc) return rc;
    if (in.ap_count > XT_WIFI_MAX_APS) return -EINVAL;
    *out = (AppNetworkSnapshot){
        .scanning=in.scanning, .connecting=in.connecting, .has_ip=in.has_ip,
        .saved=in.saved, .automatic_connecting=in.automatic_connecting,
        .current_security=present(in.current_security),
        .forget_generation=in.forget_generation, .forget_result=in.forget_result,
        .manual_wrong_key_generation=in.manual_wrong_key_generation,
        .ap_count=in.ap_count > APP_WIFI_MAX_APS ? APP_WIFI_MAX_APS : in.ap_count
    };
    switch (in.state) {
    case XT_NETWORK_STARTING: out->state = APP_NETWORK_STARTING; break;
    case XT_NETWORK_DISCONNECTED: out->state = APP_NETWORK_DISCONNECTED; break;
    case XT_NETWORK_CONNECTED: out->state = APP_NETWORK_CONNECTED; break;
    default: out->state = APP_NETWORK_STOPPED; break;
    }
#define COPY_FIELD(field) do { if (!copy_text(out->field, sizeof(out->field), \
    in.field, sizeof(in.field))) return -EINVAL; } while (0)
    COPY_FIELD(current_ssid);
    COPY_FIELD(connecting_ssid);
    COPY_FIELD(ipv4);
    COPY_FIELD(status);
    COPY_FIELD(error);
    for (size_t i = 0; i < out->ap_count; ++i) {
        COPY_FIELD(aps[i].ssid);
        out->aps[i].signal_dbm = in.aps[i].signal_dbm;
        out->aps[i].security = present(in.aps[i].security);
        out->aps[i].saved = in.aps[i].saved;
    }
#undef COPY_FIELD
    return 0;
}

static int join(const char *id, AppWifiSecurity type, int hidden, const char *key)
{
    XtWifiConnectRequest q = {.security=security(type), .hidden=!!hidden};
    if (q.security == XT_WIFI_UNSUPPORTED || !id || !*id ||
        !copy_text(q.ssid, sizeof(q.ssid), id, sizeof(q.ssid)) ||
        !copy_text(q.password, sizeof(q.password), key, sizeof(q.password))) return -EINVAL;
    int rc = xt_wifi_request_connect(&q);
    volatile char *ptr = q.password;
    for (size_t i = 0; i < sizeof(q.password); ++i) ptr[i] = 0;
    return rc;
}

static int known(const char *id, AppWifiSecurity type)
{
    return security(type) != XT_WIFI_UNSUPPORTED && xt_wifi_is_saved(id, security(type));
}
static int saved(const char *id, AppWifiSecurity type)
{
    return security(type) == XT_WIFI_UNSUPPORTED ? -EINVAL : xt_wifi_request_saved(id, security(type));
}
static int forget(const char *id, AppWifiSecurity type, int current)
{
    return security(type) == XT_WIFI_UNSUPPORTED ? -EINVAL : xt_wifi_request_forget(id, security(type), current);
}

const XtConnectivity *xt_service_wifi(void)
{
    static const XtConnectivity service = {
        .snapshot=snapshot, .is_saved=known, .scan=xt_wifi_request_scan,
        .connect=join, .saved=saved, .forget=forget
    };
    return &service;
}
