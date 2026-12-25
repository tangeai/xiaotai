// SPDX-License-Identifier: MIT
/* POSIX implementation of the 3.0 task, timer and bounded queue contracts.
 * Production clock and native thread stack sizes. The simulated host clock,
 * fault injection and fixture accounting remain in the test port. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "xiaotai/port/os.h"
#include "priority.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct xiaotai_posix_task;

/* The system's kernel objects, laid over the opaque storage of xiaotai/port/os.h. */
typedef struct {
    uintptr_t token;
} posix_task_t;

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    bool locked;
    pthread_t owner;
} posix_mutex_t;

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    bool given;
} posix_signal_t;

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    uint8_t *items;
    size_t depth, item_size, head, count;
} posix_queue_t;

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    uint32_t bits;
} posix_events_t;

typedef struct {
    pthread_mutex_t mutex;
} posix_critical_t;

#define XIAOTAI_POSIX_OBJECT_FITS(kind)                                                      \
    _Static_assert(sizeof(posix_##kind##_t) <= sizeof(xiaotai_##kind##_t),                     \
                   "POSIX " #kind " does not fit xiaotai_" #kind "_t");                       \
    _Static_assert(_Alignof(posix_##kind##_t) <= _Alignof(xiaotai_##kind##_t),                 \
                   "POSIX " #kind " needs more alignment than xiaotai_" #kind "_t")
XIAOTAI_POSIX_OBJECT_FITS(task);
XIAOTAI_POSIX_OBJECT_FITS(mutex);
XIAOTAI_POSIX_OBJECT_FITS(signal);
XIAOTAI_POSIX_OBJECT_FITS(queue);
XIAOTAI_POSIX_OBJECT_FITS(events);
XIAOTAI_POSIX_OBJECT_FITS(critical);
#define POSIX(kind, object) ((posix_##kind##_t *)(void *)(object))

struct xiaotai_posix_task {
    uintptr_t token;
    xiaotai_task_fn_t entry;
    unsigned priority;
    void *arg;
    char name[24];
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    bool notified;
    struct xiaotai_posix_task *next;
};

static __thread struct xiaotai_posix_task *s_current;
/* Native thread IDs, stack addresses and TLS storage can all be recycled.
 * Publish an opaque token only while its record is live. Notification and
 * unlink use the same short lock, so a late sender cannot touch freed TLS. */
static pthread_mutex_t s_records_lock = PTHREAD_MUTEX_INITIALIZER;
static struct xiaotai_posix_task *s_records;
static uintptr_t s_token;
static pthread_key_t s_borrowed;
static pthread_once_t s_borrowed_once = PTHREAD_ONCE_INIT;
static int s_borrowed_error;

int64_t xiaotai_time_us(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    const int64_t real = (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;

    return real;
}

void xiaotai_delay_ms(uint32_t ms)
{
    struct timespec delay = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
    while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {
    }
}

bool xiaotai_in_isr(void) { return false; }

/* Absolute CLOCK_MONOTONIC deadline for condition waits. */
static struct timespec deadline(uint32_t ms)
{
    struct timespec at;
    clock_gettime(CLOCK_MONOTONIC, &at);
    at.tv_sec += ms / 1000;
    at.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (at.tv_nsec >= 1000000000L) {
        at.tv_sec += 1;
        at.tv_nsec -= 1000000000L;
    }
    return at;
}

static void cond_init(pthread_cond_t *cond)
{
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(cond, &attr);
    pthread_condattr_destroy(&attr);
}

/* Wait until ready() holds or the timeout passes; mutex held on entry and exit. */
#define WAIT_UNTIL(cond, mutex, ready, timeout_ms)                                 \
    do {                                                                           \
        if ((timeout_ms) == XIAOTAI_WAIT_FOREVER) {                                \
            while (!(ready)) pthread_cond_wait((cond), (mutex));                   \
        } else {                                                                   \
            struct timespec until_ = deadline(timeout_ms);                         \
            while (!(ready) && pthread_cond_timedwait((cond), (mutex), &until_) == 0) { \
            }                                                                      \
        }                                                                          \
    } while (0)

static uintptr_t publish_record(struct xiaotai_posix_task *task)
{
    pthread_mutex_lock(&s_records_lock);
    if (s_token != UINTPTR_MAX) {
        task->token = ++s_token;
        task->next = s_records;
        s_records = task;
    }
    pthread_mutex_unlock(&s_records_lock);
    return task->token;
}

static void unlink_record(void *argument)
{
    struct xiaotai_posix_task *task = argument;
    pthread_mutex_lock(&s_records_lock);
    struct xiaotai_posix_task **p = &s_records;
    while (*p && *p != task) p = &(*p)->next;
    if (*p) *p = task->next;
    pthread_mutex_unlock(&s_records_lock);
    if (s_current == task) s_current = NULL;
    pthread_cond_destroy(&task->changed);
    pthread_mutex_destroy(&task->mutex);
    task->token = 0;
}

static void dispose_managed(void *argument)
{
    unlink_record(argument);
    free(argument);
}

static void borrowed_key(void)
{
    s_borrowed_error = pthread_key_create(&s_borrowed, unlink_record);
}

static void *task_main(void *argument)
{
    struct xiaotai_posix_task *task = argument;
    s_current = task;
    xt_linux_priority = task->priority;
    (void)xt_linux_prioritize(xt_linux_priority);
    pthread_cleanup_push(dispose_managed, task);
    task->entry(task->arg);
    pthread_cleanup_pop(1);
    return NULL;
}

xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task_)
{
    posix_task_t *task = POSIX(task, task_);
    if (!config || !config->entry || !config->name || config->stack_bytes == 0 || !task) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    struct xiaotai_posix_task *created = calloc(1, sizeof(*created));
    if (!created) return XIAOTAI_ERR_NO_MEM;
    created->entry = config->entry;
    created->priority = config->priority;
    created->arg = config->arg;
    snprintf(created->name, sizeof(created->name), "%s", config->name);
    pthread_mutex_init(&created->mutex, NULL);
    cond_init(&created->changed);
    task->token = publish_record(created);
    if (!task->token) {
        dispose_managed(created);
        return XIAOTAI_ERR_NO_MEM;
    }
    pthread_t thread;

    pthread_attr_t attr;
    int result = pthread_attr_init(&attr);
    if (result == 0) {
        /* uClibc threads need space for TLS, lazy binding and the library stack. */
        size_t stack = config->stack_bytes < 192u * 1024u ? 192u * 1024u : config->stack_bytes;
        result = pthread_attr_setstacksize(&attr, stack);
        if (!result) result = pthread_create(&thread, &attr, task_main, created);
        pthread_attr_destroy(&attr);
    }
    if (result) {
        task->token = 0;
        dispose_managed(created);
        return XIAOTAI_ERR_NO_MEM;
    }
    /* task_main can already have finished and freed its argument. */
    pthread_detach(thread);
    return XIAOTAI_OK;
}

void xiaotai_task_exit(void)
{
    pthread_exit(NULL);
}

bool xiaotai_task_is_current(const xiaotai_task_t *task_)
{
    const posix_task_t *task = (const posix_task_t *)(const void *)task_;
    return task && s_current && task->token == s_current->token;
}

xiaotai_err_t xiaotai_task_borrow_current(xiaotai_task_t *task_)
{
    posix_task_t *task = POSIX(task, task_);
    if (!task) return XIAOTAI_ERR_INVALID_ARG;
    static _Thread_local struct xiaotai_posix_task caller;
    if (!s_current) {
        if (pthread_once(&s_borrowed_once, borrowed_key) || s_borrowed_error)
            return XIAOTAI_ERR_NO_MEM;
        if (pthread_mutex_init(&caller.mutex, NULL) != 0) return XIAOTAI_FAIL;
        cond_init(&caller.changed);
        if (!publish_record(&caller) || pthread_setspecific(s_borrowed, &caller)) {
            unlink_record(&caller);
            return XIAOTAI_ERR_NO_MEM;
        }
        s_current = &caller;
    }
    task->token = s_current->token;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_task_set_current_priority(unsigned priority, unsigned *previous)
{
    if (xt_linux_nice(priority) != xt_linux_nice(xt_linux_priority) && xt_linux_prioritize(priority))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (previous) *previous = xt_linux_priority;
    xt_linux_priority = priority;
    return XIAOTAI_OK;
}

uint32_t xiaotai_task_current_stack_free(void) { return 0; }

xiaotai_err_t xiaotai_require_internal_stack(const char *operation)
{

    (void)operation;
    return XIAOTAI_OK;
}

void xiaotai_task_notify(xiaotai_task_t *handle_)
{
    posix_task_t *handle = POSIX(task, handle_);
    if (!handle || !handle->token) return;
    pthread_mutex_lock(&s_records_lock);
    struct xiaotai_posix_task *task = s_records;
    while (task && task->token != handle->token) task = task->next;
    if (task) {
        pthread_mutex_lock(&task->mutex);
        task->notified = true;
        pthread_cond_signal(&task->changed);
        pthread_mutex_unlock(&task->mutex);
    }
    pthread_mutex_unlock(&s_records_lock);
}

bool xiaotai_task_wait_notify(uint32_t timeout_ms)
{
    struct xiaotai_posix_task *task = s_current;
    if (!task) {
        /* A thread not created by the port (the test's main): nothing can notify it. */
        if (timeout_ms != XIAOTAI_WAIT_FOREVER) xiaotai_delay_ms(timeout_ms);
        return false;
    }
    pthread_mutex_lock(&task->mutex);
    WAIT_UNTIL(&task->changed, &task->mutex, task->notified, timeout_ms);
    const bool notified = task->notified;
    task->notified = false;
    pthread_mutex_unlock(&task->mutex);
    return notified;
}

xiaotai_err_t xiaotai_mutex_init(xiaotai_mutex_t *mutex_)
{
    posix_mutex_t *mutex = POSIX(mutex, mutex_);
    if (!mutex) return XIAOTAI_ERR_INVALID_ARG;
    memset(mutex, 0, sizeof(*mutex));
    pthread_mutex_init(&mutex->mutex, NULL);
    cond_init(&mutex->changed);
    return XIAOTAI_OK;
}

bool xiaotai_mutex_lock(xiaotai_mutex_t *mutex_, uint32_t timeout_ms)
{
    posix_mutex_t *mutex = POSIX(mutex, mutex_);
    pthread_mutex_lock(&mutex->mutex);
    WAIT_UNTIL(&mutex->changed, &mutex->mutex, !mutex->locked, timeout_ms);
    const bool acquired = !mutex->locked;
    if (acquired) {
        mutex->locked = true;
        mutex->owner = pthread_self();
    }
    pthread_mutex_unlock(&mutex->mutex);
    return acquired;
}

void xiaotai_mutex_unlock(xiaotai_mutex_t *mutex_)
{
    posix_mutex_t *mutex = POSIX(mutex, mutex_);
    pthread_mutex_lock(&mutex->mutex);
    mutex->locked = false;
    pthread_cond_broadcast(&mutex->changed);
    pthread_mutex_unlock(&mutex->mutex);
}

void xiaotai_mutex_deinit(xiaotai_mutex_t *mutex_)
{
    posix_mutex_t *mutex = POSIX(mutex, mutex_);
    if (!mutex) return;
    pthread_cond_destroy(&mutex->changed);
    pthread_mutex_destroy(&mutex->mutex);
}

xiaotai_err_t xiaotai_signal_init(xiaotai_signal_t *signal_)
{
    posix_signal_t *signal = POSIX(signal, signal_);
    if (!signal) return XIAOTAI_ERR_INVALID_ARG;
    memset(signal, 0, sizeof(*signal));
    pthread_mutex_init(&signal->mutex, NULL);
    cond_init(&signal->changed);
    return XIAOTAI_OK;
}

void xiaotai_signal_give(xiaotai_signal_t *signal_)
{
    posix_signal_t *signal = POSIX(signal, signal_);
    pthread_mutex_lock(&signal->mutex);
    signal->given = true;
    pthread_cond_broadcast(&signal->changed);
    pthread_mutex_unlock(&signal->mutex);
}

void xiaotai_signal_give_from_isr(xiaotai_signal_t *signal) { xiaotai_signal_give(signal); }

bool xiaotai_signal_take(xiaotai_signal_t *signal_, uint32_t timeout_ms)
{
    posix_signal_t *signal = POSIX(signal, signal_);
    pthread_mutex_lock(&signal->mutex);
    WAIT_UNTIL(&signal->changed, &signal->mutex, signal->given, timeout_ms);
    const bool taken = signal->given;
    signal->given = false;
    pthread_mutex_unlock(&signal->mutex);
    return taken;
}

void xiaotai_signal_deinit(xiaotai_signal_t *signal_)
{
    posix_signal_t *signal = POSIX(signal, signal_);
    if (!signal) return;
    pthread_cond_destroy(&signal->changed);
    pthread_mutex_destroy(&signal->mutex);
}

xiaotai_err_t xiaotai_queue_init(xiaotai_queue_t *queue_, size_t depth, size_t item_size,
                                 xiaotai_mem_kind_t storage)
{
    posix_queue_t *queue = POSIX(queue, queue_);
    if (!queue || depth == 0 || item_size == 0 || depth > SIZE_MAX / item_size) return XIAOTAI_ERR_INVALID_ARG;
    memset(queue, 0, sizeof(*queue));
    queue->items = xiaotai_mem_alloc(storage, depth * item_size);
    if (!queue->items) return XIAOTAI_ERR_NO_MEM;
    queue->depth = depth;
    queue->item_size = item_size;
    pthread_mutex_init(&queue->mutex, NULL);
    cond_init(&queue->changed);
    return XIAOTAI_OK;
}

bool xiaotai_queue_send(xiaotai_queue_t *queue_, const void *item, uint32_t timeout_ms)
{
    posix_queue_t *queue = POSIX(queue, queue_);
    pthread_mutex_lock(&queue->mutex);
    WAIT_UNTIL(&queue->changed, &queue->mutex, queue->count < queue->depth, timeout_ms);
    const bool sent = queue->count < queue->depth;
    if (sent) {
        const size_t tail = (queue->head + queue->count) % queue->depth;
        memcpy(queue->items + tail * queue->item_size, item, queue->item_size);
        ++queue->count;
        pthread_cond_broadcast(&queue->changed);
    }
    pthread_mutex_unlock(&queue->mutex);
    return sent;
}

void xiaotai_queue_overwrite(xiaotai_queue_t *queue_, const void *item)
{
    posix_queue_t *queue = POSIX(queue, queue_);
    pthread_mutex_lock(&queue->mutex);
    queue->head = 0;
    queue->count = 1;
    memcpy(queue->items, item, queue->item_size);
    pthread_cond_broadcast(&queue->changed);
    pthread_mutex_unlock(&queue->mutex);
}

bool xiaotai_queue_receive(xiaotai_queue_t *queue_, void *item, uint32_t timeout_ms)
{
    posix_queue_t *queue = POSIX(queue, queue_);
    pthread_mutex_lock(&queue->mutex);
    WAIT_UNTIL(&queue->changed, &queue->mutex, queue->count > 0, timeout_ms);
    const bool received = queue->count > 0;
    if (received) {
        uint8_t *slot = queue->items + queue->head * queue->item_size;
        memcpy(item, slot, queue->item_size);
        /* Credentials must not linger in a vacant ring slot. */
        memset(slot, 0, queue->item_size);
        queue->head = (queue->head + 1) % queue->depth;
        --queue->count;
        pthread_cond_broadcast(&queue->changed);
    }
    pthread_mutex_unlock(&queue->mutex);
    return received;
}

size_t xiaotai_queue_count(xiaotai_queue_t *queue_)
{
    posix_queue_t *queue = POSIX(queue, queue_);
    pthread_mutex_lock(&queue->mutex);
    const size_t count = queue->count;
    pthread_mutex_unlock(&queue->mutex);
    return count;
}

void xiaotai_queue_reset(xiaotai_queue_t *queue_)
{
    posix_queue_t *queue = POSIX(queue, queue_);
    pthread_mutex_lock(&queue->mutex);
    memset(queue->items, 0, queue->depth * queue->item_size);
    queue->head = queue->count = 0;
    pthread_cond_broadcast(&queue->changed);
    pthread_mutex_unlock(&queue->mutex);
}

void xiaotai_queue_deinit(xiaotai_queue_t *queue_)
{
    posix_queue_t *queue = POSIX(queue, queue_);
    if (!queue) return;
    volatile uint8_t *p = queue->items;
    if (p) for (size_t n = queue->depth * queue->item_size; n; --n) *p++ = 0;
    xiaotai_mem_free(queue->items);
    queue->items = NULL;
    pthread_cond_destroy(&queue->changed);
    pthread_mutex_destroy(&queue->mutex);
}

#ifndef XIAOTAI_PORT_EVENTS_FALLBACK
xiaotai_err_t xiaotai_events_init(xiaotai_events_t *events_)
{
    posix_events_t *events = POSIX(events, events_);
    if (!events) return XIAOTAI_ERR_INVALID_ARG;
    memset(events, 0, sizeof(*events));
    pthread_mutex_init(&events->mutex, NULL);
    cond_init(&events->changed);
    return XIAOTAI_OK;
}

void xiaotai_events_set(xiaotai_events_t *events_, uint32_t bits)
{
    posix_events_t *events = POSIX(events, events_);
    pthread_mutex_lock(&events->mutex);
    events->bits |= bits & 0x00ffffffU;
    pthread_cond_broadcast(&events->changed);
    pthread_mutex_unlock(&events->mutex);
}

void xiaotai_events_clear(xiaotai_events_t *events_, uint32_t bits)
{
    posix_events_t *events = POSIX(events, events_);
    pthread_mutex_lock(&events->mutex);
    events->bits &= ~bits;
    pthread_mutex_unlock(&events->mutex);
}

uint32_t xiaotai_events_get(xiaotai_events_t *events_)
{
    posix_events_t *events = POSIX(events, events_);
    pthread_mutex_lock(&events->mutex);
    const uint32_t bits = events->bits;
    pthread_mutex_unlock(&events->mutex);
    return bits;
}

uint32_t xiaotai_events_wait(xiaotai_events_t *events_, uint32_t bits, bool all, bool clear, uint32_t timeout_ms)
{
    posix_events_t *events = POSIX(events, events_);
    pthread_mutex_lock(&events->mutex);
    WAIT_UNTIL(&events->changed, &events->mutex,
               all ? (events->bits & bits) == bits : (events->bits & bits) != 0, timeout_ms);
    const uint32_t seen = events->bits;
    const bool met = all ? (seen & bits) == bits : (seen & bits) != 0;
    if (met && clear) events->bits &= ~bits;
    pthread_mutex_unlock(&events->mutex);
    return seen;
}

void xiaotai_events_deinit(xiaotai_events_t *events_)
{
    posix_events_t *events = POSIX(events, events_);
    if (!events) return;
    pthread_cond_destroy(&events->changed);
    pthread_mutex_destroy(&events->mutex);
}
#endif /* XIAOTAI_PORT_EVENTS_FALLBACK */

void xiaotai_critical_init(xiaotai_critical_t *lock_)
{
    posix_critical_t *lock = POSIX(critical, lock_);
    pthread_mutex_init(&lock->mutex, NULL);
}

void xiaotai_critical_enter(xiaotai_critical_t *lock_)
{
    posix_critical_t *lock = POSIX(critical, lock_);
    pthread_mutex_lock(&lock->mutex);
}

void xiaotai_critical_exit(xiaotai_critical_t *lock_)
{
    posix_critical_t *lock = POSIX(critical, lock_);
    pthread_mutex_unlock(&lock->mutex);
}
