// SPDX-License-Identifier: MIT
/* Host unit test for port/beken/os.c verifying mutex timeout dispatch
 * (rtos_lock_mutex, rtos_trylock_mutex, rtos_lock_mutex_timeout). */
#include "xiaotai/port/os.h"

#include <FreeRTOS.h>
#include <driver/aon_rtc.h>
#include <event_groups.h>
#include <os/os.h>
#include <queue.h>
#include <task.h>

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

static struct {
    int lock_calls;
    int trylock_calls;
    int timeout_calls;
    uint32_t last_timeout_ms;
    bool held;
} m;

static int s_dummy_mutex;

bool xiaotai_mem_has_external(void) { return false; }
bool xiaotai_mem_is_external(const void *p) { (void)p; return false; }

uint64_t bk_aon_rtc_get_us(void) { return 100000ULL; }
bk_err_t bk_rtc_gettimeofday(struct timeval *tv, void *ptz) { (void)tv; (void)ptz; return BK_OK; }
bk_err_t bk_rtc_settimeofday(const struct timeval *tv, const struct timezone *tz) { (void)tv; (void)tz; return BK_OK; }

bk_err_t rtos_create_thread(beken_thread_t *t, uint8_t p, const char *n, beken_thread_function_t f, uint32_t s, beken_thread_arg_t a) { (void)t; (void)p; (void)n; (void)f; (void)s; (void)a; return BK_OK; }
bk_err_t rtos_create_psram_thread(beken_thread_t *t, uint8_t p, const char *n, beken_thread_function_t f, uint32_t s, beken_thread_arg_t a) { (void)t; (void)p; (void)n; (void)f; (void)s; (void)a; return BK_OK; }
bk_err_t rtos_delete_thread(beken_thread_t *t) { (void)t; return BK_OK; }
void rtos_delay_milliseconds(uint32_t ms) { (void)ms; }
int rtos_is_in_interrupt_context(void) { return 0; }

bk_err_t rtos_init_mutex(beken_mutex_t *mutex) { *mutex = &s_dummy_mutex; return BK_OK; }
bk_err_t rtos_trylock_mutex(beken_mutex_t *mutex)
{
    (void)mutex;
    ++m.trylock_calls;
    if (m.held) return BK_ERR_TIMEOUT;
    m.held = true;
    return BK_OK;
}
bk_err_t rtos_lock_mutex(beken_mutex_t *mutex)
{
    (void)mutex;
    ++m.lock_calls;
    m.held = true;
    return BK_OK;
}
bk_err_t rtos_lock_mutex_timeout(beken_mutex_t *mutex, uint32_t timeout_ms)
{
    (void)mutex;
    ++m.timeout_calls;
    m.last_timeout_ms = timeout_ms;
    if (m.held) return BK_ERR_TIMEOUT;
    m.held = true;
    return BK_OK;
}
bk_err_t rtos_unlock_mutex(beken_mutex_t *mutex) { (void)mutex; m.held = false; return BK_OK; }
bk_err_t rtos_deinit_mutex(beken_mutex_t *mutex) { *mutex = NULL; m.held = false; return BK_OK; }

bk_err_t rtos_init_semaphore(beken_semaphore_t *s, int c) { (void)s; (void)c; return BK_OK; }
bk_err_t rtos_set_semaphore(beken_semaphore_t *s) { (void)s; return BK_OK; }
bk_err_t rtos_get_semaphore(beken_semaphore_t *s, uint32_t t) { (void)s; (void)t; return BK_OK; }
bk_err_t rtos_deinit_semaphore(beken_semaphore_t *s) { (void)s; return BK_OK; }

bk_err_t rtos_init_queue(beken_queue_t *q, const char *n, uint32_t sz, uint32_t cnt) { (void)q; (void)n; (void)sz; (void)cnt; return BK_OK; }
bk_err_t rtos_push_to_queue(beken_queue_t *q, void *msg, uint32_t t) { (void)q; (void)msg; (void)t; return BK_OK; }
bk_err_t rtos_pop_from_queue(beken_queue_t *q, void *msg, uint32_t t) { (void)q; (void)msg; (void)t; return BK_OK; }
bk_err_t rtos_reset_queue(beken_queue_t *q) { (void)q; return BK_OK; }
bk_err_t rtos_deinit_queue(beken_queue_t *q) { (void)q; return BK_OK; }
uint32_t rtos_enter_critical(void) { return 0U; }
void rtos_exit_critical(uint32_t f) { (void)f; }

void taskYIELD(void) {}
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return (TaskHandle_t)0x1; }
UBaseType_t uxTaskPriorityGet(TaskHandle_t t) { (void)t; return 1U; }
void vTaskPrioritySet(TaskHandle_t t, UBaseType_t p) { (void)t; (void)p; }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t) { (void)t; return 64U; }
BaseType_t xTaskNotifyGive(TaskHandle_t t) { (void)t; return pdTRUE; }
uint32_t ulTaskNotifyTake(BaseType_t c, TickType_t t) { (void)c; (void)t; return 1U; }
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q) { (void)q; return 0U; }
EventGroupHandle_t xEventGroupCreate(void) { return (EventGroupHandle_t)0x2; }
EventBits_t xEventGroupSetBits(EventGroupHandle_t g, EventBits_t b) { (void)g; return b; }
EventBits_t xEventGroupClearBits(EventGroupHandle_t g, EventBits_t b) { (void)g; return b; }
EventBits_t xEventGroupGetBits(EventGroupHandle_t g) { (void)g; return 0U; }
EventBits_t xEventGroupWaitBits(EventGroupHandle_t g, EventBits_t b, BaseType_t c, BaseType_t a, TickType_t t) { (void)g; (void)b; (void)c; (void)a; (void)t; return 0U; }
void vEventGroupDelete(EventGroupHandle_t g) { (void)g; }

int main(void)
{
    xiaotai_mutex_t mtx;
    assert(xiaotai_mutex_init(&mtx) == XIAOTAI_OK);

    /* WAIT_FOREVER -> rtos_lock_mutex */
    assert(xiaotai_mutex_lock(&mtx, XIAOTAI_WAIT_FOREVER));
    assert(m.lock_calls == 1 && m.trylock_calls == 0 && m.timeout_calls == 0);

    /* Contended 0ms -> rtos_trylock_mutex returns false */
    assert(!xiaotai_mutex_lock(&mtx, 0U));
    assert(m.trylock_calls == 1);

    /* Contended finite timeout -> rtos_lock_mutex_timeout(37) returns false */
    assert(!xiaotai_mutex_lock(&mtx, 37U));
    assert(m.timeout_calls == 1 && m.last_timeout_ms == 37U);

    /* Uncontended finite timeout -> succeeds */
    xiaotai_mutex_unlock(&mtx);
    assert(xiaotai_mutex_lock(&mtx, 50U));
    assert(m.timeout_calls == 2 && m.last_timeout_ms == 50U);

    xiaotai_mutex_unlock(&mtx);
    xiaotai_mutex_deinit(&mtx);
    puts("port_beken_os: ok");
    return 0;
}
