// SPDX-License-Identifier: MIT
/* Bring-up check of the Wi-Fi station on the ESP32-C6 coprocessor (through
 * esp_wifi_remote over ESP-Hosted), run after the network part's prepare().
 *
 * What it proves and nothing more: the radio path works (one passive scan,
 * only the number of access points is printed) and, when the board's NVS
 * already holds Wi-Fi credentials, that the station joins and gets an IPv4
 * address by DHCP; then it leaves. It never writes flash: the credentials are
 * read through the port's key-value store (read only, the 2.x layout: namespace
 * "wifi_cfg", record "credentials" or the older "ssid"/"password" strings),
 * the Wi-Fi driver keeps its configuration in RAM, and nothing it learns
 * (names, addresses, hardware addresses) is printed. No traffic beyond DHCP. */
#include "wifi_check.h"

#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"

#define SPACE "wifi_cfg"
#define SSID_MAX 32U
#define PASSWORD_MAX 64U
#define JOIN_TIMEOUT_MS 20000U
#define KV_WAIT_MS 2000U
/* A join that misses the network (not seen in that scan) is tried once more. */
#define JOIN_ATTEMPTS 2U

#define JOINED_BIT BIT0
#define ADDRESS_BIT BIT1
#define FAILED_BIT BIT2

typedef struct {
    char ssid[SSID_MAX + 1];
    char password[PASSWORD_MAX + 1];
} credentials_t;

static EventGroupHandle_t s_events;
static volatile int s_reason;

static bool terminated(const char *text, size_t capacity) { return memchr(text, '\0', capacity) != NULL; }

/* XIAOTAI_OK with credentials; XIAOTAI_ERR_NOT_FOUND when none are stored. */
static xiaotai_err_t read_credentials(credentials_t *out)
{
    memset(out, 0, sizeof(*out));
    uint8_t record[1 + sizeof(credentials_t)];
    size_t size = sizeof(record);
    xiaotai_err_t err = xiaotai_kv_get_blob_strict(SPACE, "credentials", record, &size, KV_WAIT_MS);
    if (err == XIAOTAI_OK) {
        if (size != sizeof(record) || record[0] != 1) err = XIAOTAI_FAIL;
        else memcpy(out, record + 1, sizeof(*out));
        memset(record, 0, sizeof(record));
    } else if (err == XIAOTAI_ERR_NOT_FOUND) {
        err = xiaotai_kv_get_str(SPACE, "ssid", out->ssid, sizeof(out->ssid), KV_WAIT_MS);
        if (err == XIAOTAI_OK)
            err = xiaotai_kv_get_str(SPACE, "password", out->password, sizeof(out->password), KV_WAIT_MS);
    }
    if (err == XIAOTAI_OK && (!out->ssid[0] || !terminated(out->ssid, sizeof(out->ssid)) ||
                              !terminated(out->password, sizeof(out->password))))
        err = XIAOTAI_FAIL;
    if (err != XIAOTAI_OK) memset(out, 0, sizeof(*out));
    return err;
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        xEventGroupSetBits(s_events, JOINED_BIT);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *e = data;
        s_reason = e ? e->reason : -1;
        xEventGroupSetBits(s_events, FAILED_BIT);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(s_events, ADDRESS_BIT);
    }
}

unsigned wifi_check(void)
{
    unsigned failures = 0;
    s_events = xEventGroupCreate();
    if (!s_events) return 1;
    esp_err_t err = esp_netif_init();
    if (err == ESP_OK) {
        err = esp_event_loop_create_default();
        if (err == ESP_ERR_INVALID_STATE) err = ESP_OK; /* ESP-Hosted may have created it */
    }
    esp_netif_t *sta = err == ESP_OK ? esp_netif_create_default_wifi_sta() : NULL;
    if (!sta && err == ESP_OK) err = ESP_FAIL;
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = 0;
    int64_t began = xiaotai_time_us();
    if (err == ESP_OK) err = esp_wifi_init(&init);
    if (err == ESP_OK) err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    if (err == ESP_OK) err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) err = esp_wifi_start();
    printf("wifi station start 0x%x in %u ms (configuration in RAM only)\n", (unsigned)err,
           (unsigned)((xiaotai_time_us() - began) / 1000));
    if (err != ESP_OK) return failures + 1;

    wifi_scan_config_t scan = {.scan_type = WIFI_SCAN_TYPE_PASSIVE, .scan_time.passive = 120};
    uint16_t found = 0;
    began = xiaotai_time_us();
    err = esp_wifi_scan_start(&scan, true);
    if (err == ESP_OK) err = esp_wifi_scan_get_ap_num(&found);
    (void)esp_wifi_clear_ap_list();
    printf("wifi passive scan 0x%x in %u ms: %u access points\n", (unsigned)err,
           (unsigned)((xiaotai_time_us() - began) / 1000), (unsigned)found);
    if (err != ESP_OK) ++failures;

    credentials_t creds;
    const xiaotai_err_t stored = read_credentials(&creds);
    if (stored != XIAOTAI_OK) {
        printf("wifi credentials in NVS (read only): %s, join skipped\n",
               stored == XIAOTAI_ERR_NOT_FOUND ? "none" : "unreadable");
    } else {
        printf("wifi credentials in NVS (read only): found\n");
        wifi_config_t config = {0};
        memcpy(config.sta.ssid, creds.ssid, strlen(creds.ssid));
        memcpy(config.sta.password, creds.password, strlen(creds.password));
        memset(&creds, 0, sizeof(creds));
        err = esp_wifi_set_config(WIFI_IF_STA, &config);
        memset(&config, 0, sizeof(config));
        unsigned joined_ms = 0, address_ms = 0, attempt = 0;
        EventBits_t bits = 0;
        while (err == ESP_OK && attempt < JOIN_ATTEMPTS && !(bits & ADDRESS_BIT)) {
            if (attempt++) {
                printf("wifi join attempt %u failed (reason %d), trying again\n", attempt - 1, (int)s_reason);
                (void)esp_wifi_disconnect();
                xiaotai_delay_ms(500);
            }
            xEventGroupClearBits(s_events, JOINED_BIT | ADDRESS_BIT | FAILED_BIT);
            joined_ms = 0;
            bits = 0;
            began = xiaotai_time_us();
            err = esp_wifi_connect();
            while (err == ESP_OK) {
                bits = xEventGroupWaitBits(s_events, JOINED_BIT | ADDRESS_BIT | FAILED_BIT, pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(JOIN_TIMEOUT_MS));
                const unsigned now = (unsigned)((xiaotai_time_us() - began) / 1000);
                if ((bits & JOINED_BIT) && !joined_ms) joined_ms = now ? now : 1;
                if ((bits & (ADDRESS_BIT | FAILED_BIT)) || !bits || now >= JOIN_TIMEOUT_MS) break;
                xEventGroupClearBits(s_events, JOINED_BIT);
            }
        }
        if (bits & ADDRESS_BIT) {
            address_ms = (unsigned)((xiaotai_time_us() - began) / 1000);
            printf("wifi join (attempt %u): associated in %u ms, IPv4 address by DHCP in %u ms\n", attempt,
                   joined_ms, address_ms);
        } else {
            printf("wifi join 0x%x: %s (reason %d)\n", (unsigned)err,
                   (bits & FAILED_BIT) ? "disconnected" : "no address in time", (int)s_reason);
            ++failures;
        }
        (void)esp_wifi_disconnect();
    }
    err = esp_wifi_stop();
    printf("wifi station stop 0x%x\n", (unsigned)err);
    if (err != ESP_OK) ++failures;
    return failures;
}
