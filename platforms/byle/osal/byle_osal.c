/* Beken rtos_* compatibility on uC/OS-II (BR28).
 *
 * Semantic notes:
 *  - Beken/FreeRTOS timeout 0 means "do not wait". uC/OS timeout 0 means
 *    "wait forever", so 0 maps to os_*_accept() (non-blocking) instead.
 *  - Beken thread stacks are bytes; uC/OS os_task_create takes words.
 *  - A uC/OS task must not return. rtos_delete_thread(NULL) requests self
 *    deletion and parks if the kernel refuses.
 */
#include "byle_osal.h"
#include "xiaotai_session_diag.h"
#include "byle_compat.h"
#include "xiaotai_log.h"

#include <stdlib.h>
#include <string.h>

#define TAG "byle_osal"
#define BYLE_STACK_PAGE_BYTES 128U
/* BR28 uC/OS emu_stack_limit_set uses p_stk_base + 76 as its lower limit. */
#define BYLE_STACK_GUARD_BYTES 76U

extern unsigned int xPortGetFreeHeapSize(void);
extern unsigned int xPortGetMinimumEverFreeHeapSize(void);
extern unsigned int xPortGetPhysiceMemorySize(void);
extern void vStackMemoryDebug(void);
extern void *uxTaskStack(void *tcb);
extern unsigned int uxTaskStackDepth(void *tcb);

/* Clean candidate has no virtual-stack observer or task stack sampling. */
void byle_log_task_stack(const char *stage) {(void)stage;}

uint32_t byle_get_free_physical_bytes(void)
{
    return xPortGetPhysiceMemorySize();
}

void byle_log_runtime_memory(const char *stage)
{
    unsigned physical = byle_get_free_physical_bytes();
    BK_LOGI(TAG, "memory stage=%s heap_free_bytes=%u heap_min_bytes=%u physical_free_bytes=%u physical_free_pages=%u page_bytes=%u\n",
            stage, xPortGetFreeHeapSize(), xPortGetMinimumEverFreeHeapSize(),
            physical, physical / BYLE_STACK_PAGE_BYTES, BYLE_STACK_PAGE_BYTES);
    byle_log_task_stack(stage);
}

void byle_log_stack_snapshot(const char *stage)
{
    byle_log_runtime_memory(stage);
    BK_LOGI(TAG, "stack snapshot begin stage=%s page_bytes=%u heap_free_bytes=%u heap_min_bytes=%u\n",
            stage, BYLE_STACK_PAGE_BYTES, xPortGetFreeHeapSize(),
            xPortGetMinimumEverFreeHeapSize());
    vStackMemoryDebug();
    BK_LOGI(TAG, "stack snapshot end stage=%s\n", stage);
}

typedef struct {
    uint8_t *buffer;
    uint32_t item_size;
    uint32_t depth;
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    OS_SEM sem;
    OS_MUTEX mutex;
    bool sem_ready;
    bool mutex_ready;
} xt_queue_t;

static uint32_t ms_to_ticks(uint32_t ms)
{
    uint32_t ticks = (ms + 9U) / 10U;
    return ticks == 0U ? 1U : ticks;
}

#include "byle_thread_records.inc"

int rtos_init_mutex(beken_mutex_t *mutex)
{
    if (mutex == NULL) return -1;
    OS_MUTEX *handle = (OS_MUTEX *)calloc(1, sizeof(*handle));
    if (handle == NULL) return -2;
    int rc = os_mutex_create(handle);
    if (rc != 0) {
        free(handle);
        return rc;
    }
    *mutex = handle;
    return 0;
}

int rtos_deinit_mutex(beken_mutex_t *mutex)
{
    if (mutex == NULL || *mutex == NULL) return -1;
    int rc = os_mutex_del(*mutex, 0);
    free(*mutex);
    *mutex = NULL;
    return rc;
}

int rtos_lock_mutex(beken_mutex_t *mutex)
{
    if (mutex == NULL || *mutex == NULL) return -1;
    return os_mutex_pend(*mutex, 0);
}

int rtos_lock_mutex_timeout(beken_mutex_t *mutex, uint32_t timeout_ms)
{
    if (mutex == NULL || *mutex == NULL) return -1;
    if (timeout_ms == 0U) return os_mutex_pend(*mutex, 1);
    return os_mutex_pend(*mutex, ms_to_ticks(timeout_ms));
}

int rtos_trylock_mutex(beken_mutex_t *mutex)
{
    if (mutex == NULL || *mutex == NULL) return -1;
    return os_mutex_pend(*mutex, 1);
}

int rtos_unlock_mutex(beken_mutex_t *mutex)
{
    if (mutex == NULL || *mutex == NULL) return -1;
    return os_mutex_post(*mutex);
}

int rtos_init_semaphore(beken_semaphore_t *semaphore, int count)
{
    if (semaphore == NULL) return -1;
    OS_SEM *handle = (OS_SEM *)calloc(1, sizeof(*handle));
    if (handle == NULL) return -2;
    int rc = os_sem_create(handle, count);
    if (rc != 0) {
        free(handle);
        return rc;
    }
    *semaphore = handle;
    return 0;
}

int rtos_deinit_semaphore(beken_semaphore_t *semaphore)
{
    if (semaphore == NULL || *semaphore == NULL) return -1;
    int rc = os_sem_del(*semaphore, 0);
    free(*semaphore);
    *semaphore = NULL;
    return rc;
}

int rtos_get_semaphore(beken_semaphore_t *semaphore, uint32_t timeout_ms)
{
    if (semaphore == NULL || *semaphore == NULL) return -1;
    if (timeout_ms == 0U) return os_sem_pend(*semaphore, 1);
    return os_sem_pend(*semaphore, ms_to_ticks(timeout_ms));
}

int rtos_set_semaphore(beken_semaphore_t *semaphore)
{
    if (semaphore == NULL || *semaphore == NULL) return -1;
    return os_sem_post(*semaphore);
}

int rtos_init_queue(beken_queue_t *queue, const char *name,
                    uint32_t item_size, uint32_t item_count)
{
    (void)name;
    if (queue == NULL || item_size == 0U || item_count == 0U) return -1;
    xt_queue_t *q = (xt_queue_t *)calloc(1, sizeof(*q));
    if (q == NULL) return -2;
    q->buffer = (uint8_t *)calloc(item_count, item_size);
    if (q->buffer == NULL) {
        free(q);
        return -2;
    }
    q->item_size = item_size;
    q->depth = item_count;
    if (os_sem_create(&q->sem, 0) != 0) {
        free(q->buffer);
        free(q);
        return -3;
    }
    q->sem_ready = true;
    if (os_mutex_create(&q->mutex) != 0) {
        (void)os_sem_del(&q->sem, 0);
        free(q->buffer);
        free(q);
        return -3;
    }
    q->mutex_ready = true;
    *queue = q;
    return 0;
}

int rtos_deinit_queue(beken_queue_t *queue)
{
    if (queue == NULL || *queue == NULL) return -1;
    xt_queue_t *q = (xt_queue_t *)*queue;
    if (q->mutex_ready) (void)os_mutex_del(&q->mutex, 0);
    if (q->sem_ready) (void)os_sem_del(&q->sem, 0);
    free(q->buffer);
    free(q);
    *queue = NULL;
    return 0;
}

int rtos_push_to_queue(beken_queue_t *queue, void *item, uint32_t timeout_ms)
{
    if (queue == NULL || *queue == NULL || item == NULL) return -1;
    xt_queue_t *q = (xt_queue_t *)*queue;
    uint32_t waited = 0U;
    for (;;) {
        (void)os_mutex_pend(&q->mutex, 0);
        if (q->count < q->depth) {
            memcpy(q->buffer + q->tail * q->item_size, item, q->item_size);
            q->tail = (q->tail + 1U) % q->depth;
            ++q->count;
            (void)os_mutex_post(&q->mutex);
            (void)os_sem_post(&q->sem);
            xsd_observe(2,(uintptr_t)q,q->item_size,0);
            return 0;
        }
        (void)os_mutex_post(&q->mutex);
        if (timeout_ms == 0U || waited >= timeout_ms) {
            xsd_observe(2,(uintptr_t)q,q->item_size,-1);
            return -1;
        }
        os_time_dly(1);
        waited += 10U;
    }
}

int rtos_pop_from_queue(beken_queue_t *queue, void *item, uint32_t timeout_ms)
{
    if (queue == NULL || *queue == NULL || item == NULL) return -1;
    xt_queue_t *q = (xt_queue_t *)*queue;
    int rc = (timeout_ms == 0U) ? os_sem_pend(&q->sem, 1)
                                : os_sem_pend(&q->sem, ms_to_ticks(timeout_ms));
    if (rc != 0) return rc;
    (void)os_mutex_pend(&q->mutex, 0);
    if (q->count == 0U) {
        (void)os_mutex_post(&q->mutex);
        return -1;
    }
    memcpy(item, q->buffer + q->head * q->item_size, q->item_size);
    q->head = (q->head + 1U) % q->depth;
    --q->count;
    (void)os_mutex_post(&q->mutex);
    xsd_observe(4,(uintptr_t)q,q->item_size,0);
    return 0;
}

static int create_thread(beken_thread_t *thread, uint8_t priority,
                         const char *name, void (*entry)(void *argument),
                         uint32_t stack_bytes, void *argument, uint8_t core)
{
    if (entry == NULL || name == NULL) return -1;
    byle_reap_t *record=byle_thread_reserve(name,entry,argument);
    if (record==NULL) return BK_ERR_BUSY;
    uint8_t prio = priority;
    if (prio == 0U) prio = 5U;
    if (prio > 7U) prio = 7U;
    uint32_t words = stack_bytes / 4U;
    if (words < 256U) words = 256U;
    int rc = core ? os_task_create_affinity_core(byle_thread_run, record, prio,
                                                words, 0, record->name, core)
                  : os_task_create(byle_thread_run, record, prio, words, 0, record->name);
    if (rc != 0) { CPU_CRITICAL_ENTER(); record->state=THREAD_DONE; CPU_CRITICAL_EXIT(); }
    if (rc == 0 && thread != NULL) *thread = name;
    return rc;
}

int byle_create_cpu1_thread(beken_thread_t *thread, uint8_t priority,
                            const char *name, void (*entry)(void *argument),
                            uint32_t stack_bytes, void *argument)
{
    return create_thread(thread, priority, name, entry, stack_bytes, argument, 1);
}

int rtos_create_thread(beken_thread_t *thread, uint8_t priority,
                       const char *name, void (*entry)(void *argument),
                       uint32_t stack_bytes, void *argument)
{
    return create_thread(thread, priority, name, entry, stack_bytes, argument, 0);
}

int rtos_create_psram_thread(beken_thread_t *thread, uint8_t priority,
                             const char *name, void (*entry)(void *argument),
                             uint32_t stack_bytes, void *argument)
{
    return create_thread(thread, priority, name, entry, stack_bytes, argument, 0);
}

int rtos_create_sram_thread(beken_thread_t *thread, uint8_t priority,
                            const char *name, void (*entry)(void *argument),
                            uint32_t stack_bytes, void *argument)
{
    return create_thread(thread, priority, name, entry, stack_bytes, argument, 0);
}

int rtos_delete_thread(beken_thread_t *thread)
{
    if (thread == NULL || *thread == NULL) {
        byle_thread_exit();
        return 0;
    }
    int rc = os_task_del(*thread);
    *thread = NULL;
    return rc;
}

uint32_t rtos_get_time(void)
{
    return (uint32_t)jiffies_msec();
}

void rtos_delay_milliseconds(uint32_t milliseconds)
{
    uint32_t ticks = milliseconds / 10U;
    if (ticks == 0U) ticks = 1U;
    os_time_dly((int)ticks);
}

uint32_t rtos_get_free_heap_size(void) { return xPortGetFreeHeapSize(); }
uint32_t rtos_get_minimum_free_heap_size(void) { return xPortGetMinimumEverFreeHeapSize(); }
uint32_t rtos_get_psram_free_heap_size(void) { return 0U; }
uint32_t rtos_get_psram_minimum_free_heap_size(void) { return 0U; }

uint32_t rtos_enter_critical(void)
{
    CPU_CRITICAL_ENTER();
    return 0U;
}

void rtos_exit_critical(uint32_t token)
{
    (void)token;
    CPU_CRITICAL_EXIT();
}

int bk_get_mac(uint8_t mac[6], int type)
{
    (void)type;
    if (mac == NULL) return -1;
    memset(mac, 0, 6);
    int rc = wifi_get_mac(mac);
    /* The original Liangniu driver returns 1 after copying the address. */
    if (rc != 0 && rc != 1) {
        BK_LOGW("byle_osal", "Wi-Fi MAC driver failed rc=%d\n", rc);
        return -1;
    }
    static const uint8_t empty[6] = {0};
    if ((mac[0] & 1U) != 0U || memcmp(mac, empty, sizeof(empty)) == 0) {
        BK_LOGW("byle_osal", "Wi-Fi MAC invalid driver_rc=%d\n", rc);
        return -1;
    }
    return 0;
}
