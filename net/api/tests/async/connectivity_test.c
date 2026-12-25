// SPDX-License-Identifier: MIT
#include "xiaotai/terminal_runtime.h"
#include "xiaotai/port/wifi.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static XtNetworkSnapshot scan;
int xt_wifi_snapshot(XtNetworkSnapshot *out) { *out=scan; return 0; }
int xt_wifi_request_scan(void) { return 0; }
int xt_wifi_request_connect(const XtWifiConnectRequest *r)
{
    assert(r->security==XT_WIFI_WPA2_PSK && r->hidden);
    assert(!strcmp(r->ssid,"private") && !strcmp(r->password,"test-only"));
    return 0;
}
int xt_wifi_request_forget(const char *id,XtWifiSecurity s,int current)
{
    assert(!strcmp(id,"lab") && s==XT_WIFI_OPEN && current);
    return -ESTALE;
}
int xt_wifi_request_saved(const char *id,XtWifiSecurity s)
{
    return !strcmp(id,"lab") && s==XT_WIFI_WPA_PSK ? 0 : -EINVAL;
}
int xt_wifi_is_saved(const char *id,XtWifiSecurity s)
{
    return !strcmp(id,"private") && s==XT_WIFI_WPA2_PSK;
}
int main(void)
{
    const XtConnectivity *service=xt_service_wifi();
    scan=(XtNetworkSnapshot){.state=XT_NETWORK_CONNECTED,.has_ip=1,.ipv4="192.0.2.5",
        .current_ssid="lab",.current_security=XT_WIFI_OPEN,.saved=1,.ap_count=2,
        .aps={{.ssid="lab",.signal_dbm=-54,.security=XT_WIFI_OPEN,.saved=1},
              {.ssid="other",.signal_dbm=-62,.security=XT_WIFI_UNSUPPORTED}},
        .forget_generation=12,.forget_result=-ESTALE,.manual_wrong_key_generation=17};
    AppNetworkSnapshot v;
    assert(!service->snapshot(&v) && v.ap_count==2 && v.state==APP_NETWORK_CONNECTED);
    assert(v.has_ip && !strcmp(v.ipv4,"192.0.2.5") && !strcmp(v.current_ssid,"lab"));
    assert(v.current_security==APP_WIFI_OPEN && v.aps[0].saved && v.aps[0].signal_dbm==-54);
    assert(v.aps[1].security==APP_WIFI_UNSUPPORTED && !strcmp(v.aps[1].ssid,"other"));
    assert(v.forget_generation==12 && v.forget_result==-ESTALE && v.manual_wrong_key_generation==17);
    assert(service->is_saved("private",APP_WIFI_WPA2_PSK));
    assert(!service->is_saved("private",APP_WIFI_OPEN));
    assert(!service->connect("private",APP_WIFI_WPA2_PSK,1,"test-only"));
    assert(service->connect("lab",APP_WIFI_UNSUPPORTED,0,"")==-EINVAL);
    assert(service->forget("lab",APP_WIFI_OPEN,1)==-ESTALE);
    assert(!service->saved("lab",APP_WIFI_WPA_PSK));
    scan.ap_count=XT_WIFI_MAX_APS+1;
    assert(service->snapshot(&v)==-EINVAL);
    scan.ap_count=1;
    memset(scan.aps[0].ssid,'x',sizeof(scan.aps[0].ssid));
    assert(service->snapshot(&v)==-EINVAL);
    puts("connectivity: public snapshot, hidden identity, key and invalid scan passed");
}
