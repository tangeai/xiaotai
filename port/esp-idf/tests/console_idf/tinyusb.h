// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#define CONFIG_TINYUSB_DESC_MANUFACTURER_STRING "maker"
#define CONFIG_TINYUSB_DESC_PRODUCT_STRING "product"
#define CONFIG_TINYUSB_DESC_CDC_STRING "CDC"
#define configTICK_RATE_HZ 1000
#define portMAX_DELAY UINT32_MAX
#define pdTRUE 1
#define tskIDLE_PRIORITY 0
typedef unsigned UBaseType_t;
typedef uint32_t TickType_t;
typedef void *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateBinary(void);
void vSemaphoreDelete(SemaphoreHandle_t sem);
int xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks);
void xSemaphoreGive(SemaphoreHandle_t sem);
TickType_t xTaskGetTickCount(void);
void vTaskDelay(TickType_t ticks);
static inline unsigned uxTaskPriorityGet(void *task) { (void)task; return 1; }
static inline void vTaskPrioritySet(void *task, unsigned p) { (void)task; (void)p; }

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NO_MEM 0x101
#define ESP_MAC_BASE 0
#define TINYUSB_CDC_ACM_0 0
#define TINYUSB_EVENT_ATTACHED 0
#define TINYUSB_EVENT_DETACHED 1
typedef struct { int id; } tinyusb_event_t;
typedef struct { struct { bool dtr, rts; } line_state_changed_data; } cdcacm_event_t;
typedef struct {
    void (*event_cb)(tinyusb_event_t *, void *);
    struct { const char **string; size_t string_count; } descriptor;
} tinyusb_config_t;
#define TINYUSB_DEFAULT_CONFIG(cb) { .event_cb = (cb) }
typedef struct {
    int cdc_port;
    void (*callback_rx)(int, cdcacm_event_t *);
    void (*callback_line_state_changed)(int, cdcacm_event_t *);
} tinyusb_config_cdcacm_t;
esp_err_t esp_read_mac(uint8_t *mac, int kind);
esp_err_t tinyusb_driver_install(const tinyusb_config_t *config);
esp_err_t tinyusb_driver_uninstall(void);
esp_err_t tinyusb_cdcacm_init(const tinyusb_config_cdcacm_t *acm);
esp_err_t tinyusb_cdcacm_deinit(int itf);
esp_err_t tinyusb_cdcacm_read(int itf, uint8_t *buf, size_t size, size_t *n);
size_t tinyusb_cdcacm_write_queue(int itf, const uint8_t *data, size_t size);
esp_err_t tinyusb_cdcacm_write_flush(int itf, uint32_t timeout);
bool tud_ready(void);
void esp_restart(void);
