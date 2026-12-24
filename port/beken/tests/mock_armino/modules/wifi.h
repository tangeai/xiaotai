// SPDX-License-Identifier: MIT
#pragma once
#include <modules/wifi_types.h>

bk_err_t bk_wifi_sta_set_config(const wifi_sta_config_t *config);
bk_err_t bk_wifi_sta_start(void);
bk_err_t bk_wifi_sta_stop(void);
bk_err_t bk_wifi_ap_set_config(const wifi_ap_config_t *config);
bk_err_t bk_wifi_ap_start(void);
bk_err_t bk_wifi_ap_stop(void);
bk_err_t bk_wifi_scan_start(const void *scan_config);
bk_err_t bk_wifi_scan_get_result(wifi_scan_result_t *scan_result);
void bk_wifi_scan_free_result(wifi_scan_result_t *scan_result);
bk_err_t bk_wifi_sta_get_link_status(wifi_link_status_t *link_status);
