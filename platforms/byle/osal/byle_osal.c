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
#include "byle_compat.h"

#include <stdlib.h>
#include <string.h>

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

static void byle_thread_exit(void)
{
    if (os_task_del_req(OS_TASK_SELF) == OS_TASK_DEL_REQ) {
        (void)os_task_del_res(OS_TASK_SELF);
    }
    for (;;) {
        os_time_dly(100);
    }
}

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
            return 0;
        }
        (void)os_mutex_post(&q->mutex);
        if (timeout_ms == 0U || waited >= timeout_ms) return -1;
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
    return 0;
}

static int create_thread(beken_thread_t *thread, uint8_t priority,
                         const char *name, void (*entry)(void *argument),
                         uint32_t stack_bytes, void *argument)
{
    if (entry == NULL || name == NULL) return -1;
    uint8_t prio = priority;
    if (prio == 0U) prio = 5U;
    if (prio > 7U) prio = 7U;
    uint32_t words = stack_bytes / 4U;
    if (words < 256U) words = 256U;
    int rc = os_task_create(entry, argument, prio, words, 0, name);
    if (rc == 0 && thread != NULL) *thread = name;
    return rc;
}

int rtos_create_thread(beken_thread_t *thread, uint8_t priority,
                       const char *name, void (*entry)(void *argument),
                       uint32_t stack_bytes, void *argument)
{
    return create_thread(thread, priority, name, entry, stack_bytes, argument);
}

int rtos_create_psram_thread(beken_thread_t *thread, uint8_t priority,
                             const char *name, void (*entry)(void *argument),
                             uint32_t stack_bytes, void *argument)
{
    return create_thread(thread, priority, name, entry, stack_bytes, argument);
}

int rtos_create_sram_thread(beken_thread_t *thread, uint8_t priority,
                            const char *name, void (*entry)(void *argument),
                            uint32_t stack_bytes, void *argument)
{
    return create_thread(thread, priority, name, entry, stack_bytes, argument);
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

/* The Byle SDK does not expose a return-valued heap query in this SDK
 * revision. Returning 0 marks the value as unavailable instead of inventing
 * a number; diagnostics use malloc_stats()/mem_stats() output. */
uint32_t rtos_get_free_heap_size(void) { return 0U; }
uint32_t rtos_get_minimum_free_heap_size(void) { return 0U; }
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
    return wifi_get_mac(mac);
}
