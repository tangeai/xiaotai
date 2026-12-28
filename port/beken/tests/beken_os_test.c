// SPDX-License-Identifier: MIT
/* Host tests for task priorities, stack placement, mutex timeout dispatch
 * and overflow-safe ms -> tick conversion at 500 Hz. */
#include "xiaotai/port/os.h"

#include <FreeRTOS.h>
#include <driver/aon_rtc.h>
#include <event_groups.h>
#include <os/os.h>
#include <queue.h>
#include <task.h>

#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static struct {
    int lock_calls;
    int trylock_calls;
    int timeout_calls;
    uint32_t last_timeout_ticks;
    bool held;
    bool has_external;
    bool stack_is_external;
    int sram_create_calls;
    int psram_create_calls;
    int default_create_calls;
    int notify_calls;
    bk_err_t next_create_rc;
    uint8_t last_priority;
    UBaseType_t current_priority;
    uint32_t last_stack_bytes;
    const char *last_name;
    void *last_arg;
} m;

static int s_dummy_mutex;
static int s_dummy_sram_task;
static int s_dummy_psram_task;
static int s_dummy_default_task;

bool xiaotai_mem_has_external(void) { return m.has_external; }
bool xiaotai_mem_is_external(const void *p) { (void)p; return m.stack_is_external; }

uint64_t bk_aon_rtc_get_us(void) { return 100000ULL; }
bk_err_t bk_rtc_gettimeofday(struct timeval *tv, void *ptz) { (void)tv; (void)ptz; return BK_OK; }
bk_err_t bk_rtc_settimeofday(const struct timeval *tv, const struct timezone *tz) { (void)tv; (void)tz; return BK_OK; }

bk_err_t rtos_create_sram_thread(beken_thread_t *t, uint8_t p, const char *n, beken_thread_function_t f, uint32_t s, beken_thread_arg_t a)
{
    (void)f;
    ++m.sram_create_calls;
    m.last_priority = p;
    m.last_name = n;
    m.last_stack_bytes = s;
    m.last_arg = a;
    if (m.next_create_rc != BK_OK) {
        const bk_err_t rc = m.next_create_rc;
        m.next_create_rc = BK_OK;
        /* Deliberately dirty *t on failure to verify rollback clears handle. */
        if (t) *t = &s_dummy_sram_task;
        return rc;
    }
    if (t) *t = &s_dummy_sram_task;
    return BK_OK;
}

bk_err_t rtos_create_thread(beken_thread_t *t, uint8_t p, const char *n, beken_thread_function_t f, uint32_t s, beken_thread_arg_t a)
{
    (void)f;
    ++m.default_create_calls;
    m.last_priority = p;
    m.last_name = n;
    m.last_stack_bytes = s;
    m.last_arg = a;
    if (t) *t = &s_dummy_default_task;
    return BK_OK;
}

bk_err_t rtos_create_psram_thread(beken_thread_t *t, uint8_t p, const char *n, beken_thread_function_t f, uint32_t s, beken_thread_arg_t a)
{
    (void)f;
    ++m.psram_create_calls;
    m.last_priority = p;
    m.last_name = n;
    m.last_stack_bytes = s;
    m.last_arg = a;
    if (m.next_create_rc != BK_OK) {
        const bk_err_t rc = m.next_create_rc;
        m.next_create_rc = BK_OK;
        if (t) *t = &s_dummy_psram_task;
        return rc;
    }
    if (t) *t = &s_dummy_psram_task;
    return BK_OK;
}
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
bk_err_t rtos_lock_mutex_timeout(beken_mutex_t *mutex, uint32_t timeout_ticks)
{
    (void)mutex;
    ++m.timeout_calls;
    m.last_timeout_ticks = timeout_ticks;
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
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return (TaskHandle_t)&s_dummy_sram_task; }
UBaseType_t uxTaskPriorityGet(TaskHandle_t t) { assert(t == NULL); return m.current_priority; }
void vTaskPrioritySet(TaskHandle_t t, UBaseType_t p) { assert(t == NULL); m.current_priority = p; }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t) { (void)t; return 64U; }
BaseType_t xTaskNotifyGive(TaskHandle_t t) { (void)t; ++m.notify_calls; return pdTRUE; }
uint32_t ulTaskNotifyTake(BaseType_t c, TickType_t t) { (void)c; (void)t; return 1U; }
UBaseType_t uxQueueMessagesWaiting(QueueHandle_t q) { (void)q; return 0U; }
EventGroupHandle_t xEventGroupCreate(void) { return (EventGroupHandle_t)0x2; }
EventBits_t xEventGroupSetBits(EventGroupHandle_t g, EventBits_t b) { (void)g; return b; }
EventBits_t xEventGroupClearBits(EventGroupHandle_t g, EventBits_t b) { (void)g; return b; }
EventBits_t xEventGroupGetBits(EventGroupHandle_t g) { (void)g; return 0U; }
EventBits_t xEventGroupWaitBits(EventGroupHandle_t g, EventBits_t b, BaseType_t c, BaseType_t a, TickType_t t) { (void)g; (void)b; (void)c; (void)a; (void)t; return 0U; }
void vEventGroupDelete(EventGroupHandle_t g) { (void)g; }

static void dummy_entry(void *arg) { (void)arg; }

static void test_task_stack_placement_and_rollback(void)
{
    xiaotai_task_t task;
    int arg_cookie = 42;

    /* Invalid args must be rejected before calling any RTOS thread creator. */
    const xiaotai_task_config_t base = {
        .name = "xiaotai_kv",
        .entry = dummy_entry,
        .arg = &arg_cookie,
        .stack_bytes = 4096U,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(NULL, &task) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_task_create(&base, NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_task_config_t bad = base;
    bad.stack_bytes = 0U;
    assert(xiaotai_task_create(&bad, &task) == XIAOTAI_ERR_INVALID_ARG);
    assert(m.sram_create_calls == 0 && m.psram_create_calls == 0 && m.default_create_calls == 0);

    /* With PSRAM present, XIAOTAI_MEM_INTERNAL MUST call rtos_create_sram_thread()
     * (never rtos_create_thread(), which routes to PSRAM under CONFIG_TASK_STACK_IN_PSRAM). */
    m.has_external = true;
    memset(&task, 0, sizeof(task));
    assert(xiaotai_task_create(&base, &task) == XIAOTAI_OK);
    assert(m.sram_create_calls == 1 && m.psram_create_calls == 0 && m.default_create_calls == 0);
    assert(strcmp(m.last_name, "xiaotai_kv") == 0 && m.last_stack_bytes == 4096U &&
           m.last_arg == &arg_cookie);
    assert(m.last_priority == 5U);
    assert(xiaotai_task_is_current(&task));

    /* XIAOTAI_MEM_DMA also allocates its stack in internal SRAM. */
    xiaotai_task_config_t dma_cfg = base;
    dma_cfg.name = "xiaotai_dma";
    dma_cfg.stack = XIAOTAI_MEM_DMA;
    assert(xiaotai_task_create(&dma_cfg, &task) == XIAOTAI_OK);
    assert(m.sram_create_calls == 2 && m.psram_create_calls == 0 && m.default_create_calls == 0);

    /* XIAOTAI_MEM_BULK with external PSRAM routes to rtos_create_psram_thread(). */
    xiaotai_task_config_t bulk_cfg = base;
    bulk_cfg.name = "at";
    bulk_cfg.stack = XIAOTAI_MEM_BULK;
    bulk_cfg.stack_bytes = 5120U;
    assert(xiaotai_task_create(&bulk_cfg, &task) == XIAOTAI_OK);
    assert(m.sram_create_calls == 2 && m.psram_create_calls == 1 && m.default_create_calls == 0);
    assert(m.last_stack_bytes == 5120U);
    assert(!xiaotai_task_is_current(&task));

    /* XIAOTAI_MEM_BULK without external PSRAM falls back to rtos_create_sram_thread(). */
    m.has_external = false;
    assert(xiaotai_task_create(&bulk_cfg, &task) == XIAOTAI_OK);
    assert(m.sram_create_calls == 3 && m.psram_create_calls == 1 && m.default_create_calls == 0);

    /* Creation failure must roll back task handle to NULL (no stale handle notify). */
    m.has_external = true;
    memset(&task, 0xA5, sizeof(task));
    m.next_create_rc = BK_ERR_NO_MEM;
    assert(xiaotai_task_create(&base, &task) == XIAOTAI_ERR_NO_MEM);
    assert(!xiaotai_task_is_current(&task));
    const int notify_before = m.notify_calls;
    xiaotai_task_notify(&task);
    assert(m.notify_calls == notify_before);

    memset(&task, 0x5A, sizeof(task));
    m.next_create_rc = BK_ERR_NO_MEM;
    assert(xiaotai_task_create(&bulk_cfg, &task) == XIAOTAI_ERR_NO_MEM);
    xiaotai_task_notify(&task);
    assert(m.notify_calls == notify_before);

    /* Never invoke rtos_create_thread() under any stack policy. */
    assert(m.default_create_calls == 0);

    /* xiaotai_require_internal_stack enforces internal-SRAM stack guard. */
    m.stack_is_external = true;
    assert(xiaotai_require_internal_stack("easyflash_init") == XIAOTAI_ERR_INVALID_STATE);
    m.stack_is_external = false;
    assert(xiaotai_require_internal_stack("easyflash_init") == XIAOTAI_OK);
}

static void test_task_priorities(void)
{
    static const struct {
        unsigned requested;
        unsigned effective;
    } cases[] = {
        {1U, 1U}, {4U, 4U}, {7U, 7U}, {8U, 8U},
        {0U, 1U}, {(unsigned)-1, 1U}, {(unsigned)INT_MIN, 1U},
        {9U, 8U}, {configMAX_PRIORITIES, 8U}, {INT_MAX, 8U},
    };
    xiaotai_task_t task;
    xiaotai_task_config_t cfg = {
        .name = "priority", .entry = dummy_entry, .stack_bytes = 4096U, .core = XIAOTAI_CORE_ANY,
    };
    m.has_external = true;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        cfg.priority = cases[i].requested;
        m.current_priority = 3U;
        unsigned previous = 0U;
        assert(xiaotai_task_set_current_priority(cfg.priority, &previous) == XIAOTAI_OK);
        assert(previous == 3U && m.current_priority == cases[i].effective);

        /* Armino converts each SDK priority back to FreeRTOS with 9 - p. */
        cfg.stack = XIAOTAI_MEM_INTERNAL;
        assert(xiaotai_task_create(&cfg, &task) == XIAOTAI_OK);
        assert(m.last_priority == 9U - m.current_priority);
        cfg.stack = XIAOTAI_MEM_BULK;
        assert(xiaotai_task_create(&cfg, &task) == XIAOTAI_OK);
        assert(m.last_priority == 9U - m.current_priority);
    }
}

int main(void)
{
    assert(configTICK_RATE_HZ == 500U);

    test_task_stack_placement_and_rollback();
    test_task_priorities();

    xiaotai_mutex_t mtx;
    assert(xiaotai_mutex_init(&mtx) == XIAOTAI_OK);

    /* WAIT_FOREVER -> rtos_lock_mutex */
    assert(xiaotai_mutex_lock(&mtx, XIAOTAI_WAIT_FOREVER));
    assert(m.lock_calls == 1 && m.trylock_calls == 0 && m.timeout_calls == 0);

    /* Contended 0ms -> rtos_trylock_mutex returns false */
    assert(!xiaotai_mutex_lock(&mtx, 0U));
    assert(m.trylock_calls == 1);

    /* At 500 Hz, 100 ms MUST convert to 50 ticks (NOT raw 100 ms!). */
    assert(!xiaotai_mutex_lock(&mtx, 100U));
    assert(m.timeout_calls == 1 && m.last_timeout_ticks == 50U);

    /* 1 ms at 500 Hz MUST round up to 1 tick (never truncate to 0!). */
    assert(!xiaotai_mutex_lock(&mtx, 1U));
    assert(m.timeout_calls == 2 && m.last_timeout_ticks == 1U);

    /* Large finite timeout MUST not overflow 32-bit multiplication. */
    assert(!xiaotai_mutex_lock(&mtx, UINT32_MAX - 1U));
    assert(m.timeout_calls == 3 && m.last_timeout_ticks == (uint32_t)((UINT64_C(0xFFFFFFFE) * 500ULL + 999ULL) / 1000ULL));

    /* Uncontended finite timeout succeeds. */
    xiaotai_mutex_unlock(&mtx);
    assert(xiaotai_mutex_lock(&mtx, 200U));
    assert(m.timeout_calls == 4 && m.last_timeout_ticks == 100U);

    xiaotai_mutex_unlock(&mtx);
    xiaotai_mutex_deinit(&mtx);
    puts("port_beken_os: ok");
    return 0;
}
