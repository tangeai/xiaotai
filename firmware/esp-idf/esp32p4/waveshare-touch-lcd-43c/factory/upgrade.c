#include <inttypes.h>
#include <string.h>
#include <stdbool.h>
extern bool xt_unversioned_c6(void);
#include "esp_app_format.h"
#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_hosted_ota.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "nvs.h"

extern const uint8_t c6_start[] asm("_binary_c6_bin_start");
extern const uint8_t c6_end[] asm("_binary_c6_bin_end");
static const char *TAG = "xiaotai-upgrade";

static esp_err_t run(void)
{
    const esp_partition_t *product = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
    esp_app_desc_t desc;
    if (!product || esp_ota_get_partition_description(product, &desc) != ESP_OK ||
        strcmp(desc.project_name, "xiaotai_esp32p4") != 0)
        return ESP_ERR_INVALID_STATE;
    ESP_LOGI(TAG, "Product: %s %s", desc.project_name, desc.version);
    esp_err_t err;
#define TRY(call) do { err = (call); if (err != ESP_OK) { ESP_LOGE(TAG, "%s failed: %s", #call, esp_err_to_name(err)); return err; } } while (0)
    TRY(nvs_flash_init());
    TRY(esp_netif_init());
    TRY(esp_event_loop_create_default());
    TRY(esp_hosted_init());
    TRY(esp_hosted_connect_to_slave());
    esp_hosted_coprocessor_fwver_t v = {0};
    vTaskDelay(pdMS_TO_TICKS(1200));
    for (int attempt = 0; attempt < 3; ++attempt) {
        err = esp_hosted_get_coprocessor_fwversion(&v);
        if (err == ESP_OK && v.major1) break;
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    bool legacy = (err != ESP_OK || !v.major1) && xt_unversioned_c6();
    if ((err != ESP_OK || !v.major1) && !legacy) return ESP_ERR_INVALID_STATE;
    if (legacy) ESP_LOGW(TAG, "Legacy C6 INIT; testing OTA begin before sending image bytes");
    else
    ESP_LOGI(TAG, "C6 version: %"PRIu32".%"PRIu32".%"PRIu32, v.major1, v.minor1, v.patch1);
    if (!legacy && v.major1 == 2 && v.minor1 == 13 && v.patch1 == 1) {
        TRY(esp_ota_set_boot_partition(product));
        ESP_LOGI(TAG, "C6 VERIFIED 2.13.1; starting XiaoTai");
        esp_restart();
    }
    if ((!v.major1 && !legacy) || v.major1 > 2 || (v.major1 == 2 &&
            (v.minor1 > 13 || (v.minor1 == 13 && v.patch1 > 1))))
        return ESP_ERR_NOT_SUPPORTED;
    nvs_handle_t state;
    TRY(nvs_open("xt_c6_upgrade", NVS_READWRITE, &state));
    uint8_t attempted = 0;
    err = nvs_get_u8(state, "attempt_2131", &attempted);
    if ((err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) || attempted) {
        ESP_LOGE(TAG, "Upgrade previously attempted or state unreadable; stopping");
        nvs_close(state);
        return ESP_ERR_INVALID_STATE;
    }
    TRY(nvs_set_u8(state, "attempt_2131", 1));
    TRY(nvs_commit(state));
    nvs_close(state);
    TRY(esp_hosted_slave_ota_begin());
    size_t size = c6_end - c6_start;
    for (size_t pos = 0; pos < size;) {
        size_t n = size - pos;
        if (n > 1024) n = 1024;
        TRY(esp_hosted_slave_ota_write((uint8_t *)(c6_start + pos), n));
        pos += n;
        if (pos % (128 * 1024) == 0) ESP_LOGI(TAG, "%zu / %zu bytes", pos, size);
    }
    TRY(esp_hosted_slave_ota_end());
    if (!legacy && v.major1 == 2 && v.minor1 >= 6) TRY(esp_hosted_slave_ota_activate());
    ESP_LOGI(TAG, "Transfer finished; waiting for C6 restart before verification");
    vTaskDelay(pdMS_TO_TICKS(10000));
    esp_restart();
    return ESP_OK;
}

void app_main(void)
{
    esp_err_t err = run();
    ESP_LOGE(TAG, "Upgrade stopped: %s. Keep the serial log.", esp_err_to_name(err));
}
