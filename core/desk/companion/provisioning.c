// SPDX-License-Identifier: MIT
/* The UI reads the provisioning worker's last snapshot. Only the owner can
 * submit a change. The worker rechecks network identity before forgetting a
 * credential and performs all association, DHCP and persistence off-owner. */
#include "internal.h"

static struct {
    atomic_uint rejected;
    atomic_uint_fast64_t observed;
    atomic_int reason;
} forget;

void provisioning_reset(void)
{
    atomic_store(&forget.rejected,0);
    atomic_store(&forget.observed,0);
    atomic_store(&forget.reason,0);
}

int provisioning_read(AppNetworkSnapshot *out)
{
    if (!out) return -EINVAL;
    *out=(AppNetworkSnapshot){.state=APP_NETWORK_STOPPED};
    const XtConnectivity *wifi=terminal.config.wifi;
    if (!wifi || !wifi->snapshot) return -ENODEV;
    int rc=wifi->snapshot(out);
    if (rc) return rc;
    unsigned dropped=atomic_load(&forget.rejected);
    if (dropped && out->forget_generation==atomic_load(&forget.observed))
        out->forget_result=atomic_load(&forget.reason);
    out->forget_generation+=dropped;
    return 0;
}
int xiaotai_ui_network_known(const char *ssid,AppWifiSecurity security)
{
    const XtConnectivity *wifi=terminal.config.wifi;
    if (!ssid || !*ssid || (unsigned)security>=APP_WIFI_UNSUPPORTED ||
        strnlen(ssid,APP_WIFI_SSID_BYTES+1)>APP_WIFI_SSID_BYTES) return 0;
    return wifi && wifi->is_saved?wifi->is_saved(ssid,security):0;
}
void provisioning_dispatch(const AppUiRequest *q)
{
    const XtConnectivity *wifi=terminal.config.wifi;
    if (!wifi) return;
    AppWifiSecurity security=(AppWifiSecurity)q->index;
    int rc=-EINVAL;
    if (q->action==APP_UI_ACT_WIFI_SCAN) {
        if (wifi->scan) rc=wifi->scan();
    } else if (q->text[0] && strlen(q->text)<=APP_WIFI_SSID_BYTES && (unsigned)security<APP_WIFI_UNSUPPORTED) {
        if (q->action==APP_UI_ACT_WIFI_CONNECT && wifi->connect) {
            rc=wifi->connect(q->text,security,!!q->value,q->secret);
        } else if (q->action==APP_UI_ACT_WIFI_SAVED && wifi->saved) rc=wifi->saved(q->text,security);
        else if (q->action==APP_UI_ACT_WIFI_FORGET && wifi->forget)
            rc=wifi->forget(q->text,security,!!q->value);
    }
    if (!rc) return;
    if (q->action==APP_UI_ACT_WIFI_FORGET) {
        /* Admission failed before the worker could advance its completion
         * counter. Close this request too, so the confirmation sheet can retry. */
        AppNetworkSnapshot snap={0};
        if (wifi->snapshot) (void)wifi->snapshot(&snap);
        atomic_store(&forget.observed,snap.forget_generation);
        atomic_store(&forget.reason,rc);
        atomic_fetch_add(&forget.rejected,1);
    }
    notice(NULL,"网络请求未受理，请检查连接后重试");
}
