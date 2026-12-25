// SPDX-License-Identifier: MIT
/* Pure-source ESP32-C6 coprocessor entry for ESP-Hosted 3.0.7 over SDIO.
 * Upstream esp_hosted 3.0.7 auto-initializes SDIO transport, RPC V2, Wi-Fi,
 * and System features (including native Req_AppGetDesc returning this image's
 * esp_app_desc_t project_name/version/idf_ver/sha256). */

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"

static const char *TAG = "xiaotai-c6-cp";

void app_main(void)
{
    ESP_LOGI(TAG, "Starting XiaoTai ESP32-C6 ESP-Hosted 3.0.7 coprocessor");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_ERROR_CHECK(esp_event_loop_create_default());
}
