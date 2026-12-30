// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "sdkconfig.h"
#include "xiaotai/app_start.h"
#include "xiaotai/esp_app.h"
#ifdef XIAOTAI_APP_USB_CDC
#include "xiaotai/port/console.h"
#endif
#include "xiaotai/port/os.h"

#define OTA_CONFIRM_TAG "xiaotai_app"
#define OTA_HEALTH_POLL_MS 1000U
#define OTA_CONFIRM_STACK_BYTES 4096U

static xiaotai_task_t s_ota_confirm_task;

static bool ota_partition_needs_confirm(const esp_partition_t *running)
{
    if (running == NULL) {
        return false;
    }
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    const esp_err_t err = esp_ota_get_state_partition(running, &state);
    return err == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
}

static void ota_confirm_if_pending(const esp_partition_t *running)
{
    if (!ota_partition_needs_confirm(running)) {
        return;
    }
    if (xiaotai_require_internal_stack("ota_confirm") != XIAOTAI_OK) {
        ESP_LOGW(OTA_CONFIRM_TAG, "skipping ota confirm: stack is not internal RAM");
        return;
    }
    const char *label = running->label[0] ? running->label : "?";
    (void)label;
    const esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        ESP_LOGI(OTA_CONFIRM_TAG, "ota image %s confirmed valid (rollback cancelled)", label);
    } else {
        ESP_LOGW(OTA_CONFIRM_TAG, "ota image %s confirm failed: 0x%x", label, (unsigned)err);
    }
}

static void ota_rollback_if_pending(const esp_partition_t *running)
{
#if defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE) && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    if (!ota_partition_needs_confirm(running)) {
        ESP_LOGW(OTA_CONFIRM_TAG, "startup failed: no pending ota image verified, skipping rollback");
        return;
    }
    if (xiaotai_require_internal_stack("ota_rollback") != XIAOTAI_OK) {
        ESP_LOGW(OTA_CONFIRM_TAG, "skipping ota rollback: stack is not internal RAM");
        return;
    }
    ESP_LOGW(OTA_CONFIRM_TAG, "ota image %s startup failed, requesting rollback and reboot", running->label);
    const esp_err_t err = esp_ota_mark_app_invalid_rollback_and_reboot();
    if (err != ESP_OK) {
        ESP_LOGW(OTA_CONFIRM_TAG, "ota rollback failed: 0x%x", (unsigned)err);
    }
#else
    (void)running;
    ESP_LOGW(OTA_CONFIRM_TAG, "startup failed: ota rollback disabled");
#endif
}

static void ota_confirm_worker(void *arg)
{
    const esp_partition_t *running = (const esp_partition_t *)arg;
    xiaotai_app_ota_health_t health = xiaotai_app_ota_health();
    while (health == XIAOTAI_APP_OTA_PENDING) {
        xiaotai_delay_ms(OTA_HEALTH_POLL_MS);
        health = xiaotai_app_ota_health();
    }
    if (health == XIAOTAI_APP_OTA_READY) {
        ota_confirm_if_pending(running);
    } else if (health == XIAOTAI_APP_OTA_START_FAILED) {
        ota_rollback_if_pending(running);
    }
    xiaotai_task_exit();
}

static void ota_confirm_schedule(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!ota_partition_needs_confirm(running)) {
        return;
    }
    const xiaotai_task_config_t task = {
        .name = "ota_confirm",
        .entry = ota_confirm_worker,
        .arg = (void *)running,
        .stack_bytes = OTA_CONFIRM_STACK_BYTES,
        .stack = XIAOTAI_MEM_INTERNAL, /* writes otadata flash */
        .priority = 1U,
        .core = XIAOTAI_CORE_ANY,
    };
    const xiaotai_err_t err = xiaotai_task_create(&task, &s_ota_confirm_task);
    if (err != XIAOTAI_OK) {
        ESP_LOGW(OTA_CONFIRM_TAG, "ota confirm task create failed: %d", (int)err);
    }
}

#ifndef XIAOTAI_OTA_CONFIRM_HOST_TEST
#include "xiaotai_product_config.h"

void app_main(void)
{
#ifdef XIAOTAI_APP_USB_CDC
    /* Keep the early console optional: startup must not depend on a USB host. */
    (void)xiaotai_console_open(NULL);
#endif
    const char *url = XIAOTAI_PRODUCT_DISCOVERY_URL;
#ifdef XIAOTAI_DISCOVERY_URL
    if (XIAOTAI_DISCOVERY_URL[0] != '\0') url = XIAOTAI_DISCOVERY_URL;
#endif
    xiaotai_esp_app_start(url, NULL);
    ota_confirm_schedule();
}
#endif
