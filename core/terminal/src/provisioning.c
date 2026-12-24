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

int app_network_snapshot(XtNetworkSnapshot *out)
{
    if (!out) return -EINVAL;
    *out=(XtNetworkSnapshot){.state=XT_NETWORK_STOPPED};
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
int app_network_is_saved(const char *ssid,XtWifiSecurity security)
{
    const XtConnectivity *wifi=terminal.config.wifi;
    return wifi && wifi->is_saved?wifi->is_saved(ssid,security):0;
}
int app_network_request_scan(void)
{
    if (!terminal.config.wifi) return -ENODEV;
    return app_ui_submit(&(AppUiRequest){.action=APP_UI_ACT_WIFI_SCAN});
}

static int network_request(AppUiAction action,const char *ssid,XtWifiSecurity security,
                           int option,const char *password)
{
    if (!terminal.config.wifi) return -ENODEV;
    if (!ssid || !*ssid || strlen(ssid)>XT_WIFI_SSID_BYTES ||
        (unsigned)security>=XT_WIFI_UNSUPPORTED || (password && strlen(password)>64)) return -EINVAL;
    AppUiRequest q={.action=action,.index=(int)security,.value=!!option};
    COPY(q.text,ssid);
    if (password) COPY(q.secret,password);
    int rc=app_ui_submit(&q);
    xiaotai_identity_wipe(&q,sizeof(q));
    return rc;
}
int app_network_request_connect(const XtWifiConnectRequest *r)
{
    if (!r || !memchr(r->ssid,0,sizeof(r->ssid)) || !memchr(r->password,0,sizeof(r->password))) return -EINVAL;
    return network_request(APP_UI_ACT_WIFI_CONNECT,r->ssid,r->security,r->hidden,r->password);
}
int app_network_request_saved(const char *ssid,XtWifiSecurity security)
{
    return network_request(APP_UI_ACT_WIFI_SAVED,ssid,security,0,NULL);
}
int app_network_request_forget(const char *ssid,XtWifiSecurity security,int allow_current)
{
    return network_request(APP_UI_ACT_WIFI_FORGET,ssid,security,allow_current,NULL);
}
void provisioning_dispatch(const AppUiRequest *q)
{
    const XtConnectivity *wifi=terminal.config.wifi;
    if (!wifi) return;
    XtWifiSecurity security=(XtWifiSecurity)q->index;
    int rc=-EINVAL;
    if (q->action==APP_UI_ACT_WIFI_SCAN) {
        if (wifi->scan) rc=wifi->scan();
    } else if (q->text[0] && strlen(q->text)<=XT_WIFI_SSID_BYTES && (unsigned)security<XT_WIFI_UNSUPPORTED) {
        if (q->action==APP_UI_ACT_WIFI_CONNECT && wifi->connect) {
            XtWifiConnectRequest req={.security=security,.hidden=!!q->value};
            memcpy(req.ssid,q->text,strlen(q->text)+1);
            COPY(req.password,q->secret);
            rc=wifi->connect(&req);
            xiaotai_identity_wipe(&req,sizeof(req));
        } else if (q->action==APP_UI_ACT_WIFI_SAVED && wifi->saved) rc=wifi->saved(q->text,security);
        else if (q->action==APP_UI_ACT_WIFI_FORGET && wifi->forget)
            rc=wifi->forget(q->text,security,!!q->value);
    }
    if (!rc) return;
    if (q->action==APP_UI_ACT_WIFI_FORGET) {
        /* Admission failed before the worker could advance its completion
         * counter. Close this request too, so the confirmation sheet can retry. */
        XtNetworkSnapshot snap={0};
        if (wifi->snapshot) (void)wifi->snapshot(&snap);
        atomic_store(&forget.observed,snap.forget_generation);
        atomic_store(&forget.reason,rc);
        atomic_fetch_add(&forget.rejected,1);
    }
    notice(NULL,"网络请求未受理，请检查连接后重试");
}
