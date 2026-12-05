#ifndef APP_NETWORK_H
#define APP_NETWORK_H

#include <stddef.h>
#include <stdint.h>

#define APP_WIFI_MAX_APS 32
#define APP_WIFI_SSID_BYTES 32

typedef enum {
    APP_WIFI_OPEN = 0,
    APP_WIFI_WPA_PSK,
    APP_WIFI_WPA2_PSK,
    APP_WIFI_UNSUPPORTED
} AppWifiSecurity;

typedef struct {
    char ssid[APP_WIFI_SSID_BYTES + 1];
    char bssid[18];
    int signal_dbm;
    AppWifiSecurity security;
    int saved; /* 0 absent, 1 usable, 2 stored but last authentication rejected. */
} AppWifiAccessPoint;

typedef enum {
    APP_NETWORK_STARTING = 0,
    APP_NETWORK_DISCONNECTED,
    APP_NETWORK_CONNECTED,
    APP_NETWORK_STOPPED
} AppNetworkState;

typedef struct {
    uint64_t generation;
    AppNetworkState state;
    int scanning;
    int connecting;
    int has_ip;
    int saved;
    char current_ssid[APP_WIFI_SSID_BYTES + 1];
    char ipv4[16];
    char status[96];
    char error[160]; /* Fixed diagnostics only; never contains a password. */
    size_t ap_count;
    AppWifiAccessPoint aps[APP_WIFI_MAX_APS];
    int automatic_connecting; /* saved-profile startup attempt; manual selection can replace it */
    AppWifiSecurity current_security; /* STATUS of the active association, otherwise APP_WIFI_UNSUPPORTED. */
    uint64_t forget_generation; /* Incremented for each completed queued forget. */
    int forget_result; /* 0 or negative errno, valid at forget_generation > 0. */
    uint64_t manual_wrong_key_generation; /* One event per user-selected attempt rejected for WRONG_KEY. */
    char connecting_ssid[APP_WIFI_SSID_BYTES + 1]; /* Actual candidate, lease check or rollback destination; empty if unknown/idle. */
} AppNetworkSnapshot;

typedef struct {
    char ssid[APP_WIFI_SSID_BYTES + 1];
    char password[65]; /* WPA passphrase 8..63 bytes or 64 hexadecimal PSK. */
    AppWifiSecurity security;
    int hidden;
} AppWifiConnectRequest;

typedef struct {
    const char *interface_name; /* default wlan0 */
    const char *control_path;   /* default /run/wpa_supplicant/<interface_name> */
    const char *state_directory; /* private, persistent; default /userdata/tirtc */
    unsigned connect_timeout_ms; /* default 30000, includes waiting for IPv4 */
    const char *run_directory; /* private; default /run/luckfox-tirtc */
} AppNetworkOptions;

/* One worker inside the application process. A supervised system DHCP client
 * may be started if no persistent owner exists.
 * Requests copy their input. Queue admission is not connection completion.
 * Returns 0 on success or a negative errno; queue-full is -EAGAIN. */
int app_network_start(const AppNetworkOptions *options);
void app_network_stop(void);
int app_network_snapshot(AppNetworkSnapshot *out);
int app_network_request_scan(void);
int app_network_request_connect(const AppWifiConnectRequest *request);
int app_network_request_saved(const char *ssid, AppWifiSecurity security);
int app_network_is_saved(const char *ssid, AppWifiSecurity security); /* Cached exact identity, including rejected keys. */
int app_network_request_forget(const char *ssid, AppWifiSecurity security, int allow_current);
int app_network_request_disconnect(void);
/* Nonblocking runtime hint only; performs no network work. Without a report the
 * worker never starts gateway recovery. media_active protects active RTC/AI
 * media. Backend errors alone are not proof of a failed Wi-Fi gateway. */
void app_network_report_runtime(int online, int media_active);

#endif
