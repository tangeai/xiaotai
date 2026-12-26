// SPDX-License-Identifier: MIT
#include "xiaotai/port/os.h"

#include "liot_os.h"
#include <string.h>

/* The application and framework run on a single core. Publish only SDK
 * handles in the opaque storage, without type-punning the public byte array. */
typedef struct {
    liot_queue_t handle;
    uint32_t bytes;
    uint32_t depth;
} queue_info_t;

_Static_assert(sizeof(liot_task_t) <= XIAOTAI_TASK_BYTES, "task storage");
_Static_assert(sizeof(liot_mutex_t) <= XIAOTAI_MUTEX_BYTES, "mutex storage");
_Static_assert(sizeof(liot_sem_t) <= XIAOTAI_SIGNAL_BYTES, "signal storage");
_Static_assert(sizeof(queue_info_t) <= XIAOTAI_QUEUE_BYTES, "queue storage");

static void *handle(const void *opaque)
{
    void *out;
    memcpy(&out, opaque, sizeof(out));
    return out;
}

/* The SDK's FromISR enter is a no-op in a normal task, while its exit
 * always restores BASEPRI. Never pair it with a task-context enter. */
static uint32_t enter(void)
{
    if (xiaotai_in_isr()) return liot_rtos_enter_critical_from_isr();
    liot_rtos_enter_critical();
    return 0;
}

static void leave(uint32_t mask)
{
    if (xiaotai_in_isr()) liot_rtos_exit_critical_from_isr(mask);
    else liot_rtos_exit_critical();
}

int64_t xiaotai_time_us(void)
{
    /* OpenKit's uptime is a wrapping millisecond counter. Serialize the
     * sample and epoch update, including if preempted by a device interrupt. */
    static uint32_t previous;
    static uint64_t epoch;
    uint32_t mask = enter();
    uint32_t now = liot_rtos_get_running_time();
    if (now < previous) epoch += UINT64_C(1) << 32;
    previous = now;
    uint64_t ms = epoch + now;
    leave(mask);
    return (int64_t)(ms * 1000u);
}

void xiaotai_delay_ms(uint32_t ms)
{
    if (ms) liot_rtos_task_sleep_ms(ms);
    else liot_rtos_task_yield();
}

static liot_task_t current(void)
{
    liot_task_t task = NULL;
    return liot_rtos_task_get_current_ref(&task) == LIOT_OSI_SUCCESS ? task : NULL;
}

/* OpenKit 1.7.0 exports thread flags without a working wait. Give each
 * framework task a binary notification. The start gate is distinct: the
 * creator can notify immediately, before the new task runs for the first time. */
typedef struct os_task {
    struct os_task *next;
    liot_task_t id;
    liot_sem_t start;
    liot_sem_t wake;
    xiaotai_task_fn_t entry;
    void *arg;
} os_task_t;

static os_task_t *tasks;

static void run(void *arg)
{
    os_task_t *self = arg;
    if (liot_rtos_semaphore_wait(self->start, LIOT_WAIT_FOREVER) == LIOT_OSI_SUCCESS) {
        self->entry(self->arg);
    }
    xiaotai_task_exit();
}

xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    if (!task || !config || !config->name || !config->entry || !config->stack_bytes ||
        config->priority > APP_PRIORITY_REALTIME || config->stack == XIAOTAI_MEM_DMA)
        return XIAOTAI_ERR_INVALID_ARG;
    /* The SDK reserves priority 1 for idle. */
    uint8_t priority = config->priority < APP_PRIORITY_LOW ? APP_PRIORITY_LOW : (uint8_t)config->priority;
    os_task_t *self = liot_rtos_calloc(1, sizeof(*self));
    if (!self) return XIAOTAI_ERR_NO_MEM;
    self->entry = config->entry;
    self->arg = config->arg;
    if (liot_rtos_semaphore_create_ex(&self->start, 0, 1) != LIOT_OSI_SUCCESS) goto fail;
    if (liot_rtos_semaphore_create_ex(&self->wake, 0, 1) != LIOT_OSI_SUCCESS) goto fail;
    if (liot_rtos_task_create(&self->id, config->stack_bytes, priority, (char *)config->name,
                              run, self) != LIOT_OSI_SUCCESS) goto fail;
    memcpy(task->opaque, &self->id, sizeof(self->id));
    liot_rtos_enter_critical();
    self->next = tasks;
    tasks = self;
    liot_rtos_exit_critical();
    (void)liot_rtos_semaphore_release(self->start);
    return XIAOTAI_OK;

fail:
    if (self->start) (void)liot_rtos_semaphore_delete(self->start);
    if (self->wake) (void)liot_rtos_semaphore_delete(self->wake);
    liot_rtos_free(self);
    return XIAOTAI_ERR_NO_MEM;
}

void xiaotai_task_exit(void)
{
    liot_task_t id = current();
    liot_rtos_enter_critical();
    os_task_t **entry = &tasks;
    while (*entry && (*entry)->id != id) entry = &(*entry)->next;
    os_task_t *self = *entry;
    if (self) *entry = self->next;
    liot_rtos_exit_critical();
    if (self) {
        (void)liot_rtos_semaphore_delete(self->start);
        (void)liot_rtos_semaphore_delete(self->wake);
        liot_rtos_free(self);
    }
    (void)liot_rtos_task_delete(NULL);
    for (;;) liot_rtos_task_sleep_ms(1000);
}

bool xiaotai_task_is_current(const xiaotai_task_t *task)
{
    if (!task || xiaotai_in_isr()) return false;
    const liot_task_t id = handle(task->opaque);
    return id && id == current();
}

xiaotai_err_t xiaotai_task_borrow_current(xiaotai_task_t *task)
{
    if (!task) return XIAOTAI_ERR_INVALID_ARG;
    liot_task_t id = current();
    if (!id) return XIAOTAI_ERR_INVALID_STATE;
    memcpy(task->opaque, &id, sizeof(id));
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_task_set_current_priority(unsigned priority, unsigned *previous)
{
    uint8_t old = 0;
    if (priority < 2 || priority > APP_PRIORITY_REALTIME) return XIAOTAI_ERR_INVALID_ARG;
    if (liot_rtos_task_change_priority(current(), (uint8_t)priority, &old) != LIOT_OSI_SUCCESS)
        return XIAOTAI_FAIL;
    if (previous) *previous = old;
    return XIAOTAI_OK;
}

uint32_t xiaotai_task_current_stack_free(void)
{
    /* The native stack high-water mark is in 32-bit stack words. */
    return liot_rtos_task_get_stack_space(current()) * sizeof(uint32_t);
}

static liot_sem_t notification_locked(liot_task_t id)
{
    for (os_task_t *p = tasks; p; p = p->next) if (p->id == id) return p->wake;
    return NULL;
}

void xiaotai_task_notify(xiaotai_task_t *task)
{
    liot_rtos_enter_critical();
    liot_sem_t wake = notification_locked(handle(task->opaque));
    if (wake) (void)liot_rtos_semaphore_release(wake);
    liot_rtos_exit_critical();
}

bool xiaotai_task_wait_notify(uint32_t ms)
{
    liot_task_t id = current();
    liot_rtos_enter_critical();
    liot_sem_t wake = notification_locked(id);
    liot_rtos_exit_critical();
    return wake && liot_rtos_semaphore_wait(wake, ms) == LIOT_OSI_SUCCESS;
}

xiaotai_err_t xiaotai_mutex_init(xiaotai_mutex_t *mutex)
{
    liot_mutex_t id = NULL;
    if (liot_rtos_mutex_create(&id) != LIOT_OSI_SUCCESS) return XIAOTAI_ERR_NO_MEM;
    memcpy(mutex->opaque, &id, sizeof(id));
    return XIAOTAI_OK;
}

bool xiaotai_mutex_lock(xiaotai_mutex_t *mutex, uint32_t ms)
{
    return liot_rtos_mutex_lock(handle(mutex->opaque), ms) == LIOT_OSI_SUCCESS;
}

void xiaotai_mutex_unlock(xiaotai_mutex_t *mutex)
{
    (void)liot_rtos_mutex_unlock(handle(mutex->opaque));
}

void xiaotai_mutex_deinit(xiaotai_mutex_t *mutex)
{
    (void)liot_rtos_mutex_delete(handle(mutex->opaque));
    memset(mutex, 0, sizeof(*mutex));
}

xiaotai_err_t xiaotai_signal_init(xiaotai_signal_t *signal)
{
    liot_sem_t id = NULL;
    if (liot_rtos_semaphore_create_ex(&id, 0, 1) != LIOT_OSI_SUCCESS) return XIAOTAI_ERR_NO_MEM;
    memcpy(signal->opaque, &id, sizeof(id));
    return XIAOTAI_OK;
}

void xiaotai_signal_give(xiaotai_signal_t *signal)
{
    (void)liot_rtos_semaphore_release(handle(signal->opaque));
}

void xiaotai_signal_give_from_isr(xiaotai_signal_t *signal)
{
    /* The same API selects the interrupt-safe queue give when IPSR is set. */
    xiaotai_signal_give(signal);
}

bool xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms)
{
    return liot_rtos_semaphore_wait(handle(signal->opaque), ms) == LIOT_OSI_SUCCESS;
}

void xiaotai_signal_deinit(xiaotai_signal_t *signal)
{
    (void)liot_rtos_semaphore_delete(handle(signal->opaque));
    memset(signal, 0, sizeof(*signal));
}

static queue_info_t info(const xiaotai_queue_t *queue)
{
    queue_info_t q;
    memcpy(&q, queue->opaque, sizeof(q));
    return q;
}

xiaotai_err_t xiaotai_queue_init(xiaotai_queue_t *queue, size_t depth, size_t bytes, xiaotai_mem_kind_t storage)
{
    if (!queue || !depth || !bytes || depth > UINT32_MAX / bytes || storage == XIAOTAI_MEM_DMA)
        return XIAOTAI_ERR_INVALID_ARG;
    queue_info_t q = {.bytes = bytes, .depth = depth};
    if (liot_rtos_queue_create(&q.handle, q.bytes, q.depth) != LIOT_OSI_SUCCESS)
        return XIAOTAI_ERR_NO_MEM;
    memcpy(queue->opaque, &q, sizeof(q));
    return XIAOTAI_OK;
}

bool xiaotai_queue_send(xiaotai_queue_t *queue, const void *item, uint32_t ms)
{
    queue_info_t q = info(queue);
    return liot_rtos_queue_release(q.handle, q.bytes, (uint8_t *)item, ms) == LIOT_OSI_SUCCESS;
}

bool xiaotai_queue_receive(xiaotai_queue_t *queue, void *item, uint32_t ms)
{
    queue_info_t q = info(queue);
    return liot_rtos_queue_wait(q.handle, item, q.bytes, ms) == LIOT_OSI_SUCCESS;
}

size_t xiaotai_queue_count(xiaotai_queue_t *queue)
{
    uint32_t count = 0;
    (void)liot_rtos_queue_get_cnt(info(queue).handle, &count);
    return count;
}

void xiaotai_queue_reset(xiaotai_queue_t *queue)
{
    (void)liot_rtos_queue_reset(info(queue).handle);
}

void xiaotai_queue_overwrite(xiaotai_queue_t *queue, const void *item)
{
    liot_rtos_enter_critical();
    xiaotai_queue_reset(queue);
    (void)xiaotai_queue_send(queue, item, 0);
    liot_rtos_exit_critical();
}

void xiaotai_queue_deinit(xiaotai_queue_t *queue)
{
    (void)liot_rtos_queue_delete(info(queue).handle);
    memset(queue, 0, sizeof(*queue));
}

void xiaotai_critical_init(xiaotai_critical_t *lock) { memset(lock, 0, sizeof(*lock)); }
void xiaotai_critical_enter(xiaotai_critical_t *lock)
{
    uint32_t mask = enter();
    memcpy(lock->opaque, &mask, sizeof(mask));
}

void xiaotai_critical_exit(xiaotai_critical_t *lock)
{
    uint32_t mask;
    memcpy(&mask, lock->opaque, sizeof(mask));
    leave(mask);
}
