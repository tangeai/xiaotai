// SPDX-License-Identifier: MIT
/* ESP32-P4 factory updater entry: upgrades factory unversioned (0.0.0) or <3.0.7
 * ESP32-C6 coprocessor firmware to embedded esp_hosted 3.0.7 over SDIO, then
 * switches the P4 boot slot permanently to validated ota_0 (xiaotai_app). */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "esp_app_format.h"
#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_hosted_ota.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "upgrade_fsm.h"

extern bool xt_unversioned_c6(void);
extern bool xt_c6_init_fw_version(uint32_t *version_out);

extern const uint8_t c6_slave_start[] asm("_binary_c6_slave_bin_start");
extern const uint8_t c6_slave_end[] asm("_binary_c6_slave_bin_end");

static const char *TAG = "xiaotai-c6-updater";

typedef struct {
    const esp_partition_t *ota0;
} updater_ctx_t;

static int hw_validate_ota0(void *raw_ctx, char project_name[32], char version[32])
{
    updater_ctx_t *ctx = raw_ctx;
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    if (!part) {
        ESP_LOGE(TAG, "ota_0 partition not found");
        return -1;
    }
    esp_app_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    esp_err_t err = esp_ota_get_partition_description(part, &desc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota_0 image header invalid: %s", esp_err_to_name(err));
        return -1;
    }
    ctx->ota0 = part;
    memcpy(project_name, desc.project_name, 32);
    project_name[31] = '\0';
    memcpy(version, desc.version, 32);
    version[31] = '\0';
    if (strcmp(project_name, XT_PRODUCT_PROJECT_NAME) != 0) {
        ESP_LOGE(TAG, "ota_0 project_name mismatch: got '%s', expected '%s'",
                 project_name, XT_PRODUCT_PROJECT_NAME);
        return -1;
    }
    ESP_LOGI(TAG, "Validated ota_0: %s %s", project_name, version);
    return 0;
}

static int hw_init_transport(void *raw_ctx)
{
    (void)raw_ctx;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        err = nvs_flash_erase();
        if (err == ESP_OK)
            err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init failed: %s", esp_err_to_name(err));
        return -1;
    }
    err = esp_netif_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_init failed: %s", esp_err_to_name(err));
        return -1;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_event_loop_create_default failed: %s", esp_err_to_name(err));
        return -1;
    }
    err = esp_hosted_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_init failed: %s", esp_err_to_name(err));
        return -1;
    }
    err = esp_hosted_connect_to_slave();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_connect_to_slave failed: %s", esp_err_to_name(err));
        return -1;
    }
    return 0;
}

static bool hw_is_unversioned_c6(void *raw_ctx)
{
    (void)raw_ctx;
    return xt_unversioned_c6();
}

static bool hw_get_init_fw_version(void *raw_ctx, uint32_t *ver_out)
{
    (void)raw_ctx;
    return xt_c6_init_fw_version(ver_out);
}

static int hw_get_rpc_fw_version(void *raw_ctx, uint32_t *ver_out)
{
    (void)raw_ctx;
    esp_hosted_coprocessor_fwver_t ver = {0};
    esp_err_t err = esp_hosted_get_coprocessor_fwversion(&ver);
    if (err != ESP_OK || !ver.major1)
        return -1;
    *ver_out = XT_C6_VERSION_PACK(ver.major1, ver.minor1, ver.patch1);
    return 0;
}

static int hw_ota_begin(void *raw_ctx)
{
    (void)raw_ctx;
    esp_err_t err = esp_hosted_slave_ota_begin();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_slave_ota_begin failed: %s", esp_err_to_name(err));
        return -1;
    }
    return 0;
}

static int hw_ota_write(void *raw_ctx, const uint8_t *chunk, size_t len)
{
    (void)raw_ctx;
    esp_err_t err = esp_hosted_slave_ota_write((uint8_t *)chunk, (uint32_t)len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_slave_ota_write failed: %s", esp_err_to_name(err));
        return -1;
    }
    return 0;
}

static int hw_ota_end(void *raw_ctx)
{
    (void)raw_ctx;
    esp_err_t err = esp_hosted_slave_ota_end();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_slave_ota_end failed: %s", esp_err_to_name(err));
        return -1;
    }
    return 0;
}

static int hw_ota_activate(void *raw_ctx)
{
    (void)raw_ctx;
    esp_err_t err = esp_hosted_slave_ota_activate();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_slave_ota_activate failed: %s", esp_err_to_name(err));
        return -1;
    }
    return 0;
}

static void hw_delay_ms(void *raw_ctx, uint32_t ms)
{
    (void)raw_ctx;
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static int hw_set_boot_ota0(void *raw_ctx)
{
    updater_ctx_t *ctx = raw_ctx;
    if (!ctx->ota0)
        return -1;
    esp_err_t err = esp_ota_set_boot_partition(ctx->ota0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition(ota_0) failed: %s", esp_err_to_name(err));
        return -1;
    }
    ESP_LOGI(TAG, "Boot slot switched to ota_0 (%s)", XT_PRODUCT_PROJECT_NAME);
    return 0;
}

static void hw_restart(void *raw_ctx)
{
    (void)raw_ctx;
    ESP_LOGI(TAG, "Restarting into ota_0");
    esp_restart();
}

static void hw_log_progress(void *raw_ctx, size_t written, size_t total)
{
    (void)raw_ctx;
    ESP_LOGI(TAG, "C6 OTA progress: %zu / %zu bytes", written, total);
}

void app_main(void)
{
    updater_ctx_t ctx = {.ota0 = NULL};
    const xt_c6_updater_ops_t ops = {
        .validate_ota0 = hw_validate_ota0,
        .init_transport = hw_init_transport,
        .is_unversioned_c6 = hw_is_unversioned_c6,
        .get_init_fw_version = hw_get_init_fw_version,
        .get_rpc_fw_version = hw_get_rpc_fw_version,
        .ota_begin = hw_ota_begin,
        .ota_write = hw_ota_write,
        .ota_end = hw_ota_end,
        .ota_activate = hw_ota_activate,
        .delay_ms = hw_delay_ms,
        .set_boot_ota0 = hw_set_boot_ota0,
        .restart = hw_restart,
        .log_progress = hw_log_progress,
    };

    const size_t image_len = (size_t)(c6_slave_end - c6_slave_start);
    ESP_LOGI(TAG, "C6 3.0.7 embedded payload size: %zu bytes", image_len);

    xt_c6_updater_report_t report = {0};
    xt_c6_updater_result_t result = xt_c6_updater_run(&ops, &ctx, c6_slave_start, image_len, &report);

    ESP_LOGE(TAG,
             "C6 factory updater stopped (%s, detected=%" PRIu32 ".%" PRIu32 ".%" PRIu32
             ", init_tlv=%d, legacy=%d, ota=%d, written=%zu). Remaining in factory slot; power cycle to retry.",
             xt_c6_updater_result_name(result),
             XT_C6_VERSION_MAJOR(report.detected_version),
             XT_C6_VERSION_MINOR(report.detected_version),
             XT_C6_VERSION_PATCH(report.detected_version),
             (int)report.version_from_init_tlv,
             (int)report.unversioned_legacy,
             (int)report.ota_performed,
             report.bytes_written);
}
