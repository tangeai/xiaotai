// SPDX-License-Identifier: MIT
/* xiaotai/port/os.h on Beken BK7258 (Armino SMP FreeRTOS / rtos_*). */
#include "xiaotai/port/os.h"
#include "bk_internal.h"

#include <driver/aon_rtc.h>
#include <os/os.h>
#include <FreeRTOS.h>
#include <event_groups.h>
#include <limits.h>
#include <queue.h>
#include <task.h>
#include <string.h>

typedef struct { beken_thread_t handle; } bk_task_t;
typedef struct { beken_mutex_t handle; } bk_mutex_t;
typedef struct { beken_semaphore_t handle; } bk_signal_t;
typedef struct { beken_queue_t handle; } bk_queue_t;
typedef struct { EventGroupHandle_t handle; } bk_events_t;
typedef struct { uint32_t irq_flags; } bk_critical_t;

#define XIAOTAI_BK_OBJECT_FITS(kind)                                                         \
    _Static_assert(sizeof(bk_##kind##_t) <= sizeof(xiaotai_##kind##_t),                      \
                   "Armino " #kind " does not fit xiaotai_" #kind "_t");                     \
    _Static_assert(_Alignof(bk_##kind##_t) <= _Alignof(xiaotai_##kind##_t),                  \
                   "Armino " #kind " needs more alignment than xiaotai_" #kind "_t")

XIAOTAI_BK_OBJECT_FITS(task);
XIAOTAI_BK_OBJECT_FITS(mutex);
XIAOTAI_BK_OBJECT_FITS(signal);
XIAOTAI_BK_OBJECT_FITS(queue);
XIAOTAI_BK_OBJECT_FITS(events);
XIAOTAI_BK_OBJECT_FITS(critical);

#define BK_OBJ(kind, obj) ((bk_##kind##_t *)(void *)(obj))

static uint32_t to_beken_timeout(uint32_t ms)
{
    return ms == XIAOTAI_WAIT_FOREVER ? BEKEN_WAIT_FOREVER : ms;
}

static TickType_t to_ticks(uint32_t ms)
{
    if (ms == XIAOTAI_WAIT_FOREVER) return portMAX_DELAY;
    if (ms == 0U) return 0;
    const uint64_t rounded = ((uint64_t)ms * configTICK_RATE_HZ + 999U) / 1000U;
    if (rounded >= (uint64_t)portMAX_DELAY) return portMAX_DELAY - 1;
    return rounded ? (TickType_t)rounded : 1;
}

int64_t xiaotai_time_us(void)
{
    return (int64_t)bk_aon_rtc_get_us();
}

void xiaotai_delay_ms(uint32_t ms)
{
    if (ms == 0U) {
        taskYIELD();
        return;
    }
    rtos_delay_milliseconds(ms);
}

bool xiaotai_in_isr(void)
{
    return rtos_is_in_interrupt_context() != 0;
}

/* Keep application tasks above idle and below the timer task (1..8 on BK7258). */
static unsigned clamp_task_priority(unsigned priority)
{
    const unsigned highest = configMAX_PRIORITIES - 2U;
    /* A negative int passed through the unsigned port API wraps above INT_MAX. */
    if (priority == 0U || priority > INT_MAX) return 1U;
    return priority > highest ? highest : priority;
}

static uint8_t to_beken_priority(unsigned priority)
{
    /* Both Armino creators apply BK_PRIORITY_TO_NATIVE_PRIORITY (9 - p).
     * Undo that inversion here. vTaskPrioritySet takes the native value. */
    _Static_assert(configMAX_PRIORITIES >= 3 && configMAX_PRIORITIES - 1U <= UINT8_MAX,
                   "Armino task priority range must fit uint8_t");
    return (uint8_t)(configMAX_PRIORITIES - 1U - clamp_task_priority(priority));
}

xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    if (!config || !config->entry || !config->name || config->stack_bytes == 0U || !task) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const uint8_t priority = to_beken_priority(config->priority);
    BK_OBJ(task, task)->handle = NULL;
    bk_err_t rc;
    if (config->stack == XIAOTAI_MEM_BULK && xiaotai_mem_has_external()) {
        rc = rtos_create_psram_thread(&BK_OBJ(task, task)->handle, priority,
                                      config->name, (beken_thread_function_t)config->entry,
                                      config->stack_bytes, (beken_thread_arg_t)config->arg);
    } else {
        /* Real bk_avdk_smp 398cab28 rtos_pub_smp.c:142 forwards rtos_create_thread()
         * to rtos_create_psram_thread() whenever CONFIG_TASK_STACK_IN_PSRAM &&
         * CONFIG_PSRAM_AS_SYS_MEMORY are enabled. Call rtos_create_sram_thread()
         * (rtos_pub_smp.c:256 -> xTaskCreatePinnedToCore -> pvPortMalloc /
         * bk_wrap_sram_malloc) so XIAOTAI_MEM_INTERNAL tasks keep stack and TCB
         * strictly in internal SRAM; FreeRTOS prvDeleteTCB() frees both via
         * vPortFree() after xiaotai_task_exit() -> rtos_delete_thread(NULL). */
        rc = rtos_create_sram_thread(&BK_OBJ(task, task)->handle, priority,
                                     config->name, (beken_thread_function_t)config->entry,
                                     config->stack_bytes, (beken_thread_arg_t)config->arg);
    }
    if (rc != BK_OK) {
        BK_OBJ(task, task)->handle = NULL;
        return XIAOTAI_ERR_NO_MEM;
    }
    return XIAOTAI_OK;
}

void xiaotai_task_exit(void)
{
    rtos_delete_thread(NULL);
    for (;;) {
    }
}

bool xiaotai_task_is_current(const xiaotai_task_t *task)
{
    if (!task) return false;
    const beken_thread_t handle = ((const bk_task_t *)(const void *)task)->handle;
    return handle != NULL && handle == (beken_thread_t)xTaskGetCurrentTaskHandle();
}

xiaotai_err_t xiaotai_task_borrow_current(xiaotai_task_t *task)
{
    if (!task) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    BK_OBJ(task, task)->handle = (beken_thread_t)xTaskGetCurrentTaskHandle();
    return BK_OBJ(task, task)->handle ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t xiaotai_task_set_current_priority(unsigned priority, unsigned *previous)
{
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    if (previous) *previous = (unsigned)uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, (UBaseType_t)clamp_task_priority(priority));
    return XIAOTAI_OK;
}

uint32_t xiaotai_task_current_stack_free(void)
{
#if defined(INCLUDE_uxTaskGetStackHighWaterMark) && INCLUDE_uxTaskGetStackHighWaterMark
    return (uint32_t)uxTaskGetStackHighWaterMark(NULL) * (uint32_t)sizeof(StackType_t);
#else
    return 0U;
#endif
}

xiaotai_err_t xiaotai_require_internal_stack(const char *operation)
{
    (void)operation;
    volatile uint32_t stack_probe = 0U;
    return xiaotai_mem_is_external((const void *)&stack_probe) ? XIAOTAI_ERR_INVALID_STATE
                                                               : XIAOTAI_OK;
}

void xiaotai_task_notify(xiaotai_task_t *task)
{
    if (task && BK_OBJ(task, task)->handle) {
        xTaskNotifyGive((TaskHandle_t)BK_OBJ(task, task)->handle);
    }
}

bool xiaotai_task_wait_notify(uint32_t timeout_ms)
{
    return ulTaskNotifyTake(pdTRUE, to_ticks(timeout_ms)) > 0U;
}

xiaotai_err_t xiaotai_mutex_init(xiaotai_mutex_t *mutex)
{
    if (!mutex) return XIAOTAI_ERR_INVALID_ARG;
    BK_OBJ(mutex, mutex)->handle = NULL;
    return bk_err_to_xiaotai(rtos_init_mutex(&BK_OBJ(mutex, mutex)->handle));
}

bool xiaotai_mutex_lock(xiaotai_mutex_t *mutex, uint32_t timeout_ms)
{
    if (!mutex || !BK_OBJ(mutex, mutex)->handle) return false;
    if (timeout_ms == XIAOTAI_WAIT_FOREVER) {
        return rtos_lock_mutex(&BK_OBJ(mutex, mutex)->handle) == BK_OK;
    }
    if (timeout_ms == 0U) {
        return rtos_trylock_mutex(&BK_OBJ(mutex, mutex)->handle) == BK_OK;
    }
    /* Real bk_avdk_smp 398cab28 rtos_pub_smp.c:539 passes the parameter straight
     * to FreeRTOS xSemaphoreTake(*mutex, ticks); convert ms -> ticks safely. */
    return rtos_lock_mutex_timeout(&BK_OBJ(mutex, mutex)->handle, (uint32_t)to_ticks(timeout_ms)) == BK_OK;
}

void xiaotai_mutex_unlock(xiaotai_mutex_t *mutex)
{
    if (mutex && BK_OBJ(mutex, mutex)->handle) {
        (void)rtos_unlock_mutex(&BK_OBJ(mutex, mutex)->handle);
    }
}

void xiaotai_mutex_deinit(xiaotai_mutex_t *mutex)
{
    if (mutex && BK_OBJ(mutex, mutex)->handle) {
        (void)rtos_deinit_mutex(&BK_OBJ(mutex, mutex)->handle);
        BK_OBJ(mutex, mutex)->handle = NULL;
    }
}

xiaotai_err_t xiaotai_signal_init(xiaotai_signal_t *signal)
{
    if (!signal) return XIAOTAI_ERR_INVALID_ARG;
    BK_OBJ(signal, signal)->handle = NULL;
    return bk_err_to_xiaotai(rtos_init_semaphore(&BK_OBJ(signal, signal)->handle, 1U));
}

void xiaotai_signal_give(xiaotai_signal_t *signal)
{
    if (signal && BK_OBJ(signal, signal)->handle) {
        (void)rtos_set_semaphore(&BK_OBJ(signal, signal)->handle);
    }
}

void xiaotai_signal_give_from_isr(xiaotai_signal_t *signal)
{
    if (signal && BK_OBJ(signal, signal)->handle) {
        (void)rtos_set_semaphore(&BK_OBJ(signal, signal)->handle);
    }
}

bool xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t timeout_ms)
{
    if (!signal || !BK_OBJ(signal, signal)->handle) return false;
    return rtos_get_semaphore(&BK_OBJ(signal, signal)->handle, to_beken_timeout(timeout_ms)) == BK_OK;
}

void xiaotai_signal_deinit(xiaotai_signal_t *signal)
{
    if (signal && BK_OBJ(signal, signal)->handle) {
        (void)rtos_deinit_semaphore(&BK_OBJ(signal, signal)->handle);
        BK_OBJ(signal, signal)->handle = NULL;
    }
}

xiaotai_err_t xiaotai_queue_init(xiaotai_queue_t *queue, size_t depth, size_t item_size,
                                 xiaotai_mem_kind_t storage)
{
    (void)storage;
    if (!queue || depth == 0U || item_size == 0U || depth > SIZE_MAX / item_size) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    BK_OBJ(queue, queue)->handle = NULL;
    return bk_err_to_xiaotai(rtos_init_queue(&BK_OBJ(queue, queue)->handle, "xt_q",
                                             (uint32_t)item_size, (uint32_t)depth));
}

bool xiaotai_queue_send(xiaotai_queue_t *queue, const void *item, uint32_t timeout_ms)
{
    if (!queue || !BK_OBJ(queue, queue)->handle || !item) return false;
    return rtos_push_to_queue(&BK_OBJ(queue, queue)->handle, (void *)item,
                              to_beken_timeout(timeout_ms)) == BK_OK;
}

void xiaotai_queue_overwrite(xiaotai_queue_t *queue, const void *item)
{
    if (!queue || !BK_OBJ(queue, queue)->handle || !item) return;
    (void)rtos_reset_queue(&BK_OBJ(queue, queue)->handle);
    (void)rtos_push_to_queue(&BK_OBJ(queue, queue)->handle, (void *)item, 0U);
}

bool xiaotai_queue_receive(xiaotai_queue_t *queue, void *item, uint32_t timeout_ms)
{
    if (!queue || !BK_OBJ(queue, queue)->handle || !item) return false;
    return rtos_pop_from_queue(&BK_OBJ(queue, queue)->handle, item,
                               to_beken_timeout(timeout_ms)) == BK_OK;
}

size_t xiaotai_queue_count(xiaotai_queue_t *queue)
{
    if (!queue || !BK_OBJ(queue, queue)->handle) return 0U;
    return (size_t)uxQueueMessagesWaiting((QueueHandle_t)BK_OBJ(queue, queue)->handle);
}

void xiaotai_queue_reset(xiaotai_queue_t *queue)
{
    if (queue && BK_OBJ(queue, queue)->handle) {
        (void)rtos_reset_queue(&BK_OBJ(queue, queue)->handle);
    }
}

void xiaotai_queue_deinit(xiaotai_queue_t *queue)
{
    if (queue && BK_OBJ(queue, queue)->handle) {
        (void)rtos_deinit_queue(&BK_OBJ(queue, queue)->handle);
        BK_OBJ(queue, queue)->handle = NULL;
    }
}

xiaotai_err_t xiaotai_events_init(xiaotai_events_t *events)
{
    if (!events) return XIAOTAI_ERR_INVALID_ARG;
    BK_OBJ(events, events)->handle = xEventGroupCreate();
    return BK_OBJ(events, events)->handle ? XIAOTAI_OK : XIAOTAI_ERR_NO_MEM;
}

void xiaotai_events_set(xiaotai_events_t *events, uint32_t bits)
{
    if (events && BK_OBJ(events, events)->handle) {
        (void)xEventGroupSetBits(BK_OBJ(events, events)->handle, (EventBits_t)bits);
    }
}

void xiaotai_events_clear(xiaotai_events_t *events, uint32_t bits)
{
    if (events && BK_OBJ(events, events)->handle) {
        (void)xEventGroupClearBits(BK_OBJ(events, events)->handle, (EventBits_t)bits);
    }
}

uint32_t xiaotai_events_get(xiaotai_events_t *events)
{
    if (!events || !BK_OBJ(events, events)->handle) return 0U;
    return (uint32_t)xEventGroupGetBits(BK_OBJ(events, events)->handle);
}

uint32_t xiaotai_events_wait(xiaotai_events_t *events, uint32_t bits, bool all, bool clear,
                             uint32_t timeout_ms)
{
    if (!events || !BK_OBJ(events, events)->handle) return 0U;
    return (uint32_t)xEventGroupWaitBits(BK_OBJ(events, events)->handle, (EventBits_t)bits,
                                         clear ? pdTRUE : pdFALSE, all ? pdTRUE : pdFALSE,
                                         to_ticks(timeout_ms));
}

void xiaotai_events_deinit(xiaotai_events_t *events)
{
    if (events && BK_OBJ(events, events)->handle) {
        vEventGroupDelete(BK_OBJ(events, events)->handle);
        BK_OBJ(events, events)->handle = NULL;
    }
}

void xiaotai_critical_init(xiaotai_critical_t *lock)
{
    if (lock) BK_OBJ(critical, lock)->irq_flags = 0U;
}

void xiaotai_critical_enter(xiaotai_critical_t *lock)
{
    const uint32_t flags = rtos_enter_critical();
    if (lock) BK_OBJ(critical, lock)->irq_flags = flags;
}

void xiaotai_critical_exit(xiaotai_critical_t *lock)
{
    const uint32_t flags = lock ? BK_OBJ(critical, lock)->irq_flags : 0U;
    rtos_exit_critical(flags);
}
