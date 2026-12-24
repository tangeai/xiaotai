// SPDX-License-Identifier: MIT
#pragma once
/* Platform-private Wi-Fi / netif primitives for Beken BK7258 (port/beken),
 * consumed by net/beken/ in Wave B2. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_BK_WIFI_SSID_MAX 33U
#define XIAOTAI_BK_WIFI_PASS_MAX 65U

typedef struct {
    char ssid[XIAOTAI_BK_WIFI_SSID_MAX];
    int8_t rssi;
    uint8_t channel;
    bool secure;
} xiaotai_bk_wifi_ap_t;

typedef struct {
    bool connected;
    bool ap_active;
    int8_t rssi;
    uint8_t mac[6];
    char ip[16];
} xiaotai_bk_wifi_status_t;

xiaotai_err_t xiaotai_bk_wifi_sta_connect(const char *ssid, const char *password);
xiaotai_err_t xiaotai_bk_wifi_sta_disconnect(void);
xiaotai_err_t xiaotai_bk_wifi_ap_start(const char *ssid, const char *password, uint8_t channel);
xiaotai_err_t xiaotai_bk_wifi_ap_stop(void);
xiaotai_err_t xiaotai_bk_wifi_scan(xiaotai_bk_wifi_ap_t *out, size_t capacity, size_t *count);
xiaotai_err_t xiaotai_bk_wifi_status(xiaotai_bk_wifi_status_t *out);

#ifdef __cplusplus
}
#endif
