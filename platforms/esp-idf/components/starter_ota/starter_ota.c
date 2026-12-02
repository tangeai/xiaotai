#include "starter_ota.h"
#include "xiaotai_ota_offer.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "psa/crypto.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OTA_READ_BYTES 4096
#define OTA_TASK_STACK 6144
#define OTA_NOTICE_US 1500000
static const char *TAG = "starter_ota";
enum phase { IDLE, ADMITTING, DOWNLOADING, VERIFIED, INSTALLING, CANCELLING };
static atomic_int phase;
static atomic_bool can_start;
static atomic_bool confirming;
static atomic_bool confirmed;
static _Atomic(const char *) result = "idle";
static xiaotai_ota_offer_t offer;
static int64_t notice_time;

static bool downloading(void)
{
    return atomic_load(&phase) == DOWNLOADING;
}

static esp_err_t receive_image(const esp_partition_t *slot)
{
    esp_http_client_config_t cfg = {
        .url = offer.url, .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 3000, .disable_auto_redirect = true,
    };
    uint8_t *buffer = heap_caps_malloc(OTA_READ_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    esp_http_client_handle_t http = esp_http_client_init(&cfg);
    esp_ota_handle_t handle = 0;
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    esp_err_t err = ESP_FAIL;
    if (!buffer || !http || !downloading()) goto done;
    if (esp_http_client_open(http, 0) != ESP_OK) goto done;
    int64_t length = esp_http_client_fetch_headers(http);
    if (esp_http_client_get_status_code(http) != 200 ||
        (length > 0 && length != offer.size) || !downloading()) goto done;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS ||
        esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) goto done;
    unsigned next_progress = 10;
    uint32_t received = 0;
    while (downloading()) {
        int n = esp_http_client_read(http, (char *)buffer, OTA_READ_BYTES);
        if (n < 0) goto done;
        if (!n) {
            if (!esp_http_client_is_complete_data_received(http)) goto done;
            break;
        }
        if ((uint32_t)n > offer.size - received || !downloading() ||
            psa_hash_update(&hash, buffer, n) != PSA_SUCCESS ||
            esp_ota_write(handle, buffer, n) != ESP_OK) goto done;
        received += n;
        while ((uint64_t)received * 100 >= (uint64_t)next_progress * offer.size) {
            ESP_LOGI(TAG, "OTA download %u%%", next_progress);
            next_progress += 10;
        }
    }
    uint8_t digest[32];
    size_t digest_size;
    if (!downloading() || received != offer.size ||
        psa_hash_finish(&hash, digest, sizeof(digest), &digest_size) != PSA_SUCCESS ||
        digest_size != sizeof(digest) || memcmp(digest, offer.digest, sizeof(digest))) goto done;
    err = esp_ota_end(handle);
    handle = 0;
    if (err == ESP_OK) {
        esp_app_desc_t desc;
        char expected[sizeof(desc.version)];
        int n = snprintf(expected, sizeof(expected), "%s+build.%lu", offer.version,
                         (unsigned long)offer.build);
        if (n < 0 || n >= sizeof(expected) ||
            esp_ota_get_partition_description(slot, &desc) != ESP_OK ||
            strncmp(desc.project_name, esp_app_get_description()->project_name, sizeof(desc.project_name)) ||
            strncmp(desc.version, expected, sizeof(desc.version))) err = ESP_ERR_INVALID_VERSION;
    }
done:
    if (handle) esp_ota_abort(handle);
    psa_hash_abort(&hash);
    if (http) esp_http_client_cleanup(http);
    free(buffer);
    return err;
}

static void download_task(void *arg)
{
    const esp_partition_t *slot = arg;
    ESP_LOGI(TAG, "OTA download started, slot=%s size=%lu", slot->label, (unsigned long)offer.size);
    esp_err_t err = receive_image(slot);
    int expected = DOWNLOADING;
    if (err == ESP_OK && atomic_compare_exchange_strong(&phase, &expected, VERIFIED)) {
        ESP_LOGI(TAG, "OTA size, digest and application identity verified");
        while (atomic_load(&phase) == VERIFIED) vTaskDelay(pdMS_TO_TICKS(25));
        if (atomic_load(&phase) == INSTALLING) {
            err = esp_ota_set_boot_partition(slot);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "OTA installed, rebooting into %s", slot->label);
                esp_restart();
            }
        }
    }
    const char *why = atomic_load(&phase) == CANCELLING ? "interrupted" : "failed";
    atomic_store(&result, why);
    ESP_LOGW(TAG, "OTA %s (%s)", why, esp_err_to_name(err));
    atomic_store(&phase, IDLE);
    vTaskDelete(NULL);
}

void starter_ota_offer(const char *response, const char *version, uint32_t build)
{
    const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
    int expected = IDLE;
    if (!slot || !atomic_compare_exchange_strong(&phase, &expected, ADMITTING)) return;
    int found = xiaotai_ota_parse_offer(response, version, build, slot->size, &offer);
    ESP_LOGI(TAG, "OTA check result=%d", found);
    expected = ADMITTING;
    if (found == 1 && atomic_load(&can_start) &&
        atomic_compare_exchange_strong(&phase, &expected, DOWNLOADING)) {
        if (xTaskCreate(download_task, "ota_download", OTA_TASK_STACK, (void *)slot, 3, NULL) == pdPASS)
            return;
        atomic_store(&result, "no_memory");
    } else {
        atomic_store(&result, found < 0 ? "invalid_offer" : found ? "busy" : "up_to_date");
    }
    atomic_store(&phase, IDLE);
}

bool starter_ota_service(bool idle, bool events_waiting)
{
    atomic_store(&can_start, idle);
    int state = atomic_load(&phase);
    if (!idle) {
        while ((state == ADMITTING || state == DOWNLOADING || state == VERIFIED) &&
               !atomic_compare_exchange_weak(&phase, &state, CANCELLING)) {}
    }
    if (state != VERIFIED || !idle) notice_time = 0;
    else if (!notice_time) notice_time = esp_timer_get_time();
    else if (!events_waiting && esp_timer_get_time() - notice_time >= OTA_NOTICE_US)
        atomic_store(&phase, INSTALLING);
    return atomic_load(&phase) == INSTALLING;
}

static void confirm_task(void *unused)
{
    esp_ota_img_states_t state;
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_err_t err = esp_ota_get_state_partition(running, &state);
    if (err == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        err = esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "OTA confirmation %s", esp_err_to_name(err));
    }
    if (err == ESP_OK || err == ESP_ERR_NOT_FOUND) atomic_store(&confirmed, true);
    const esp_partition_t *previous = esp_ota_get_last_invalid_partition();
    if (previous) ESP_LOGI(TAG, "OTA rollback history: %s", previous->label);
    atomic_store(&confirming, false);
    vTaskDelete(NULL);
}

void starter_ota_profile_accepted(void)
{
    if (atomic_load(&confirmed) || atomic_exchange(&confirming, true)) return;
    if (xTaskCreate(confirm_task, "ota_confirm", 4096, NULL, 3, NULL) != pdPASS)
        atomic_store(&confirming, false);
}

bool starter_ota_reboot_notice(void)
{
    int state = atomic_load(&phase);
    return state == VERIFIED || state == INSTALLING;
}

const char *starter_ota_status(void)
{
    switch (atomic_load(&phase)) {
    case DOWNLOADING: return "downloading";
    case VERIFIED: return "verified";
    case INSTALLING: return "installing";
    default: return atomic_load(&result);
    }
}
