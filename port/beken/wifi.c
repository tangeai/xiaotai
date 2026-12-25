// SPDX-License-Identifier: MIT
/* Beken BK7258 Wi-Fi / netif platform wrapper for net/beken/ (Wave B2). */
#include "wifi_bk.h"
#include "bk_internal.h"

#include <components/netif.h>
#include <components/system.h>
#include <modules/wifi.h>
#include <string.h>

static bool s_ap_active;

xiaotai_err_t xiaotai_bk_wifi_sta_connect(const char *ssid, const char *password)
{
    if (!ssid || !*ssid || strlen(ssid) >= XIAOTAI_BK_WIFI_SSID_MAX) return XIAOTAI_ERR_INVALID_ARG;
    if (password && strlen(password) >= XIAOTAI_BK_WIFI_PASS_MAX) return XIAOTAI_ERR_INVALID_ARG;

    wifi_sta_config_t cfg = WIFI_DEFAULT_STA_CONFIG();
    memset(cfg.ssid, 0, sizeof(cfg.ssid));
    memset(cfg.password, 0, sizeof(cfg.password));
    strncpy(cfg.ssid, ssid, sizeof(cfg.ssid) - 1U);
    if (password && *password) {
        strncpy(cfg.password, password, sizeof(cfg.password) - 1U);
    } else {
        cfg.security = WIFI_SECURITY_NONE;
    }
    bk_err_t rc = bk_wifi_sta_set_config(&cfg);
    if (rc == BK_OK) rc = bk_wifi_sta_start();
    return bk_err_to_xiaotai(rc);
}

xiaotai_err_t xiaotai_bk_wifi_sta_disconnect(void)
{
    return bk_err_to_xiaotai(bk_wifi_sta_stop());
}

xiaotai_err_t xiaotai_bk_wifi_ap_start(const char *ssid, const char *password, uint8_t channel)
{
    if (!ssid || !*ssid || strlen(ssid) >= XIAOTAI_BK_WIFI_SSID_MAX) return XIAOTAI_ERR_INVALID_ARG;
    if (password && strlen(password) >= XIAOTAI_BK_WIFI_PASS_MAX) return XIAOTAI_ERR_INVALID_ARG;

    wifi_ap_config_t cfg = WIFI_DEFAULT_AP_CONFIG();
    memset(cfg.ssid, 0, sizeof(cfg.ssid));
    memset(cfg.password, 0, sizeof(cfg.password));
    strncpy(cfg.ssid, ssid, sizeof(cfg.ssid) - 1U);
    if (password && *password) {
        strncpy(cfg.password, password, sizeof(cfg.password) - 1U);
    } else {
        cfg.security = WIFI_SECURITY_NONE;
    }
    /* Per bk_avdk_smp 398cab28 ap/include/modules/wifi_types.h:542, channel is uint8_t (0=default). */
    cfg.channel = (channel >= 1U && channel <= 13U) ? channel : 0U;

    bk_err_t rc = bk_wifi_ap_set_config(&cfg);
    if (rc == BK_OK) rc = bk_wifi_ap_start();
    if (rc == BK_OK) s_ap_active = true;
    return bk_err_to_xiaotai(rc);
}

xiaotai_err_t xiaotai_bk_wifi_ap_stop(void)
{
    const bk_err_t rc = bk_wifi_ap_stop();
    if (rc == BK_OK) s_ap_active = false;
    return bk_err_to_xiaotai(rc);
}

xiaotai_err_t xiaotai_bk_wifi_scan(xiaotai_bk_wifi_ap_t *out, size_t capacity, size_t *count)
{
    if (!count || (capacity > 0U && !out)) return XIAOTAI_ERR_INVALID_ARG;
    *count = 0U;
    const bk_err_t rc = bk_wifi_scan_start(NULL);
    if (rc != BK_OK) return bk_err_to_xiaotai(rc);

    wifi_scan_result_t result = {0};
    const bk_err_t grc = bk_wifi_scan_get_result(&result);
    if (grc != BK_OK) return bk_err_to_xiaotai(grc);

    size_t copied = 0U;
    if (result.ap_num > 0 && result.aps != NULL) {
        for (int i = 0; i < result.ap_num && copied < capacity; ++i) {
            xiaotai_bk_wifi_ap_t *dst = &out[copied++];
            memset(dst, 0, sizeof(*dst));
            strncpy(dst->ssid, result.aps[i].ssid, sizeof(dst->ssid) - 1U);
            dst->rssi = (int8_t)result.aps[i].rssi;
            dst->channel = (uint8_t)result.aps[i].channel;
            dst->secure = result.aps[i].security != WIFI_SECURITY_NONE;
        }
    }
    bk_wifi_scan_free_result(&result);
    *count = copied;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_bk_wifi_status(xiaotai_bk_wifi_status_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    out->ap_active = s_ap_active;
    (void)bk_get_mac(out->mac, MAC_TYPE_BASE);

    wifi_link_status_t link = {0};
    if (bk_wifi_sta_get_link_status(&link) == BK_OK && link.state == WIFI_LINKSTATE_STA_GOT_IP) {
        out->connected = true;
        out->rssi = (int8_t)link.rssi;
        netif_ip4_config_t ip4 = {0};
        if (bk_netif_get_ip4_config(NETIF_IF_STA, &ip4) == BK_OK) {
            strncpy(out->ip, ip4.ip, sizeof(out->ip) - 1U);
        }
    }
    return XIAOTAI_OK;
}
