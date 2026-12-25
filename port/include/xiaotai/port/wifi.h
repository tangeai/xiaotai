// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/wifi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *interface_name; /* default wlan0 */
    const char *control_path;   /* default /run/wpa_supplicant/<interface_name> */
    const char *state_directory; /* private persistent directory */
    unsigned connect_timeout_ms; /* default 30000, includes waiting for IPv4 */
    const char *run_directory; /* private runtime directory */
} XtNetworkOptions;

/* One worker inside the application process. A supervised system DHCP client
 * may be started if no persistent owner exists.
 * Requests copy their input. Queue admission is not connection completion.
 * Returns 0 on success or a negative errno; queue-full is -EAGAIN. */
int xt_wifi_start(const XtNetworkOptions *options);
void xt_wifi_stop(void);
int xt_wifi_snapshot(XtNetworkSnapshot *out);
int xt_wifi_request_scan(void);
int xt_wifi_request_connect(const XtWifiConnectRequest *request);
int xt_wifi_request_saved(const char *ssid, XtWifiSecurity security);
int xt_wifi_is_saved(const char *ssid, XtWifiSecurity security); /* Cached exact identity, including rejected keys. */
int xt_wifi_request_forget(const char *ssid, XtWifiSecurity security, int allow_current);
int xt_wifi_request_disconnect(void);
/* Nonblocking runtime hint only; performs no network work. Without a report the
 * worker never starts gateway recovery. media_active protects active RTC/AI
 * media. Backend errors alone are not proof of a failed Wi-Fi gateway. */
void xt_wifi_report_runtime(int online, int media_active);

#ifdef __cplusplus
}
#endif
