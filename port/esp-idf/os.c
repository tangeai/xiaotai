// SPDX-License-Identifier: MIT
/* xiaotai/port/os.h on ESP-IDF FreeRTOS. Thin wrappers: no extra tasks or heap. */
#include "xiaotai/port/os.h"

#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

/* The FreeRTOS objects, laid over the opaque storage of xiaotai/port/os.h.
 * Kernel state must stay in internal RAM: keep the objects in static storage
 * or XIAOTAI_MEM_INTERNAL. */
typedef struct { TaskHandle_t handle; } esp_task_t;
typedef struct { StaticSemaphore_t storage; SemaphoreHandle_t handle; } esp_mutex_t;
typedef struct { StaticSemaphore_t storage; SemaphoreHandle_t handle; } esp_signal_t;
typedef struct { StaticQueue_t storage; QueueHandle_t handle; uint8_t *items; } esp_queue_t;
typedef struct { StaticEventGroup_t storage; EventGroupHandle_t handle; } esp_events_t;
typedef struct { portMUX_TYPE mux; } esp_critical_t;

#define XIAOTAI_ESP_OBJECT_FITS(kind)                                                        \
    _Static_assert(sizeof(esp_##kind##_t) <= sizeof(xiaotai_##kind##_t),                       \
                   "FreeRTOS " #kind " does not fit xiaotai_" #kind "_t");                     \
    _Static_assert(_Alignof(esp_##kind##_t) <= _Alignof(xiaotai_##kind##_t),                   \
                   "FreeRTOS " #kind " needs more alignment than xiaotai_" #kind "_t")
XIAOTAI_ESP_OBJECT_FITS(task);
XIAOTAI_ESP_OBJECT_FITS(mutex);
XIAOTAI_ESP_OBJECT_FITS(signal);
XIAOTAI_ESP_OBJECT_FITS(queue);
XIAOTAI_ESP_OBJECT_FITS(events);
XIAOTAI_ESP_OBJECT_FITS(critical);
#define ESP(kind, object) ((esp_##kind##_t *)(void *)(object))

/* Rounds up, and any non-zero time is at least one tick: pdMS_TO_TICKS rounds
 * down, which below 1 kHz turns a 1 ms yield into vTaskDelay(0) and starves
 * every lower-priority task (xiaotai/port/os.h). */
static TickType_t ticks(uint32_t ms)
{
    if (ms == XIAOTAI_WAIT_FOREVER) return portMAX_DELAY;
    if (ms == 0) return 0;
    const uint64_t rounded = ((uint64_t)ms * configTICK_RATE_HZ + 999U) / 1000U;
    if (rounded >= (uint64_t)portMAX_DELAY) return portMAX_DELAY - 1;
    return rounded ? (TickType_t)rounded : 1;
}

int64_t xiaotai_time_us(void) { return esp_timer_get_time(); }

void xiaotai_delay_ms(uint32_t ms) { vTaskDelay(ticks(ms)); }

bool xiaotai_in_isr(void) { return xPortInIsrContext(); }

xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    if (!config || !config->entry || !config->name || config->stack_bytes == 0 || !task ||
        config->priority >= configMAX_PRIORITIES) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const BaseType_t core = config->core == XIAOTAI_CORE_ANY || config->core >= portNUM_PROCESSORS
                                ? tskNO_AFFINITY
                                : (BaseType_t)config->core;
    if (config->stack == XIAOTAI_MEM_BULK && xiaotai_mem_has_external()) {
        return xTaskCreatePinnedToCoreWithCaps(config->entry, config->name, config->stack_bytes, config->arg,
                                               config->priority, &ESP(task, task)->handle, core,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS
                   ? XIAOTAI_OK : XIAOTAI_ERR_NO_MEM;
    }
    /* IDF's dynamic task allocator keeps the TCB and stack internal. Using
     * it here also lets self-deletion succeed without creating a cleanup task. */
    return xTaskCreatePinnedToCore(config->entry, config->name, config->stack_bytes, config->arg,
                                   config->priority, &ESP(task, task)->handle, core) == pdPASS
               ? XIAOTAI_OK : XIAOTAI_ERR_NO_MEM;
}

void xiaotai_task_exit(void)
{
    if (esp_ptr_external_ram(esp_cpu_get_sp())) vTaskDeleteWithCaps(NULL);
    else vTaskDelete(NULL);
    for (;;) {
    }
}

bool xiaotai_task_is_current(const xiaotai_task_t *task)
{
    return task && ((const esp_task_t *)(const void *)task)->handle &&
           ((const esp_task_t *)(const void *)task)->handle == xTaskGetCurrentTaskHandle();
}

xiaotai_err_t xiaotai_task_borrow_current(xiaotai_task_t *task)
{
    if (!task) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    ESP(task, task)->handle = xTaskGetCurrentTaskHandle();
    return ESP(task, task)->handle ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t xiaotai_task_set_current_priority(unsigned priority, unsigned *previous)
{
    if (priority >= configMAX_PRIORITIES) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    if (previous) *previous = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, (UBaseType_t)priority);
    return XIAOTAI_OK;
}

uint32_t xiaotai_task_current_stack_free(void)
{
#if INCLUDE_uxTaskGetStackHighWaterMark
    return (uint32_t)uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
#elif INCLUDE_uxTaskGetStackHighWaterMark2
    return (uint32_t)uxTaskGetStackHighWaterMark2(NULL) * sizeof(StackType_t);
#else
    return 0;
#endif
}

xiaotai_err_t xiaotai_require_internal_stack(const char *operation)
{
    /* Match the cache-freeze contract; the current CPU SP also covers main
     * and system tasks that were not created by xiaotai_task_create(). */
    const void *sp = (const void *)esp_cpu_get_sp();
    if (esp_ptr_in_dram(sp)) return XIAOTAI_OK;
#if CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP
    if (esp_ptr_in_rtc_dram_fast(sp)) return XIAOTAI_OK;
#endif
    ESP_LOGE("xiaotai_os", "cache-unsafe task stack: task=%s operation=%s sp=%p",
             pcTaskGetName(NULL), operation ? operation : "?", sp);
    return XIAOTAI_ERR_INVALID_STATE;
}

void xiaotai_task_notify(xiaotai_task_t *task)
{
    if (task && ESP(task, task)->handle) xTaskNotifyGive(ESP(task, task)->handle);
}

bool xiaotai_task_wait_notify(uint32_t timeout_ms) { return ulTaskNotifyTake(pdTRUE, ticks(timeout_ms)) > 0; }

xiaotai_err_t xiaotai_mutex_init(xiaotai_mutex_t *mutex)
{
    if (!mutex) return XIAOTAI_ERR_INVALID_ARG;
    ESP(mutex, mutex)->handle = xSemaphoreCreateMutexStatic(&ESP(mutex, mutex)->storage);
    return ESP(mutex, mutex)->handle ? XIAOTAI_OK : XIAOTAI_FAIL;
}

bool xiaotai_mutex_lock(xiaotai_mutex_t *mutex, uint32_t timeout_ms)
{
    return xSemaphoreTake(ESP(mutex, mutex)->handle, ticks(timeout_ms)) == pdTRUE;
}

void xiaotai_mutex_unlock(xiaotai_mutex_t *mutex) { xSemaphoreGive(ESP(mutex, mutex)->handle); }

void xiaotai_mutex_deinit(xiaotai_mutex_t *mutex)
{
    if (mutex && ESP(mutex, mutex)->handle) vSemaphoreDelete(ESP(mutex, mutex)->handle);
    if (mutex) ESP(mutex, mutex)->handle = NULL;
}

xiaotai_err_t xiaotai_signal_init(xiaotai_signal_t *signal)
{
    if (!signal) return XIAOTAI_ERR_INVALID_ARG;
    ESP(signal, signal)->handle = xSemaphoreCreateBinaryStatic(&ESP(signal, signal)->storage);
    return ESP(signal, signal)->handle ? XIAOTAI_OK : XIAOTAI_FAIL;
}

void xiaotai_signal_give(xiaotai_signal_t *signal) { xSemaphoreGive(ESP(signal, signal)->handle); }

void xiaotai_signal_give_from_isr(xiaotai_signal_t *signal)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(ESP(signal, signal)->handle, &woken);
    portYIELD_FROM_ISR(woken);
}

bool xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t timeout_ms)
{
    return xSemaphoreTake(ESP(signal, signal)->handle, ticks(timeout_ms)) == pdTRUE;
}

void xiaotai_signal_deinit(xiaotai_signal_t *signal)
{
    if (signal && ESP(signal, signal)->handle) vSemaphoreDelete(ESP(signal, signal)->handle);
    if (signal) ESP(signal, signal)->handle = NULL;
}

xiaotai_err_t xiaotai_queue_init(xiaotai_queue_t *queue, size_t depth, size_t item_size,
                                 xiaotai_mem_kind_t storage)
{
    if (!queue || depth == 0 || item_size == 0 || depth > SIZE_MAX / item_size) return XIAOTAI_ERR_INVALID_ARG;
    ESP(queue, queue)->items = xiaotai_mem_alloc(storage, depth * item_size);
    if (!ESP(queue, queue)->items) return XIAOTAI_ERR_NO_MEM;
    ESP(queue, queue)->handle = xQueueCreateStatic(depth, item_size, ESP(queue, queue)->items, &ESP(queue, queue)->storage);
    if (!ESP(queue, queue)->handle) {
        xiaotai_mem_free(ESP(queue, queue)->items);
        ESP(queue, queue)->items = NULL;
        return XIAOTAI_FAIL;
    }
    return XIAOTAI_OK;
}

bool xiaotai_queue_send(xiaotai_queue_t *queue, const void *item, uint32_t timeout_ms)
{
    return xQueueSend(ESP(queue, queue)->handle, item, ticks(timeout_ms)) == pdTRUE;
}

void xiaotai_queue_overwrite(xiaotai_queue_t *queue, const void *item) { xQueueOverwrite(ESP(queue, queue)->handle, item); }

bool xiaotai_queue_receive(xiaotai_queue_t *queue, void *item, uint32_t timeout_ms)
{
    return xQueueReceive(ESP(queue, queue)->handle, item, ticks(timeout_ms)) == pdTRUE;
}

size_t xiaotai_queue_count(xiaotai_queue_t *queue) { return uxQueueMessagesWaiting(ESP(queue, queue)->handle); }

void xiaotai_queue_reset(xiaotai_queue_t *queue) { xQueueReset(ESP(queue, queue)->handle); }

void xiaotai_queue_deinit(xiaotai_queue_t *queue)
{
    if (!queue) return;
    if (ESP(queue, queue)->handle) vQueueDelete(ESP(queue, queue)->handle);
    xiaotai_mem_free(ESP(queue, queue)->items);
    ESP(queue, queue)->handle = NULL;
    ESP(queue, queue)->items = NULL;
}

xiaotai_err_t xiaotai_events_init(xiaotai_events_t *events)
{
    if (!events) return XIAOTAI_ERR_INVALID_ARG;
    ESP(events, events)->handle = xEventGroupCreateStatic(&ESP(events, events)->storage);
    return ESP(events, events)->handle ? XIAOTAI_OK : XIAOTAI_FAIL;
}

void xiaotai_events_set(xiaotai_events_t *events, uint32_t bits) { xEventGroupSetBits(ESP(events, events)->handle, bits); }

void xiaotai_events_clear(xiaotai_events_t *events, uint32_t bits) { xEventGroupClearBits(ESP(events, events)->handle, bits); }

uint32_t xiaotai_events_get(xiaotai_events_t *events) { return xEventGroupGetBits(ESP(events, events)->handle); }

uint32_t xiaotai_events_wait(xiaotai_events_t *events, uint32_t bits, bool all, bool clear, uint32_t timeout_ms)
{
    return xEventGroupWaitBits(ESP(events, events)->handle, bits, clear ? pdTRUE : pdFALSE, all ? pdTRUE : pdFALSE,
                               ticks(timeout_ms));
}

void xiaotai_events_deinit(xiaotai_events_t *events)
{
    if (events && ESP(events, events)->handle) vEventGroupDelete(ESP(events, events)->handle);
    if (events) ESP(events, events)->handle = NULL;
}

void xiaotai_critical_init(xiaotai_critical_t *lock) { portMUX_INITIALIZE(&ESP(critical, lock)->mux); }

void xiaotai_critical_enter(xiaotai_critical_t *lock) { portENTER_CRITICAL_SAFE(&ESP(critical, lock)->mux); }

void xiaotai_critical_exit(xiaotai_critical_t *lock) { portEXIT_CRITICAL_SAFE(&ESP(critical, lock)->mux); }
