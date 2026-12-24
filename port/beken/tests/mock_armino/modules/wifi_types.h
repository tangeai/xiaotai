// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

#define WIFI_SSID_STR_LEN 33
#define WIFI_PASSWORD_LEN 65

typedef enum {
    WIFI_SECURITY_NONE = 0,
    WIFI_SECURITY_WPA2_MIXED = 6,
    WIFI_SECURITY_AUTO = 12,
} wifi_security_t;

typedef enum {
    WIFI_LINKSTATE_STA_IDLE = 0,
    WIFI_LINKSTATE_STA_GOT_IP = 4,
} wifi_link_state_t;

typedef struct {
    char ssid[WIFI_SSID_STR_LEN];
    uint8_t bssid[6];
    uint8_t channel;
    wifi_security_t security;
    char password[WIFI_PASSWORD_LEN];
    uint8_t reserved[32];
} wifi_sta_config_t;

#define WIFI_DEFAULT_STA_CONFIG() \
    { .ssid = "sta_default_ssid", .bssid = {0}, .channel = 0, \
      .security = WIFI_SECURITY_AUTO, .password = "12345678", .reserved = {0} }

/* Matches bk_avdk_smp 398cab28 ap/include/modules/wifi_types.h:542: channel is uint8_t! */
typedef struct {
    char ssid[WIFI_SSID_STR_LEN];
    char password[WIFI_PASSWORD_LEN];
    uint8_t channel;
    wifi_security_t security;
    uint8_t hidden : 1;
    uint8_t max_con;
    uint8_t reserved[32];
} wifi_ap_config_t;

#define WIFI_DEFAULT_AP_CONFIG() \
    { .ssid = "ap_default_ssid", .password = "", .channel = 0, \
      .security = WIFI_SECURITY_WPA2_MIXED, .hidden = 0, .max_con = 0, .reserved = {0} }

typedef struct {
    char ssid[WIFI_SSID_STR_LEN];
    int8_t rssi;
    uint8_t channel;
    wifi_security_t security;
} wifi_scan_ap_info_t;

typedef struct {
    int ap_num;
    wifi_scan_ap_info_t *aps;
} wifi_scan_result_t;

typedef struct {
    wifi_link_state_t state;
    int8_t rssi;
} wifi_link_status_t;
