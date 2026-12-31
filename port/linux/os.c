// SPDX-License-Identifier: MIT
/* POSIX implementation of the 3.0 task, timer and bounded queue contracts.
 * Production clock and native thread stack sizes. The simulated host clock,
 * fault injection and fixture accounting remain in the test port. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "xiaotai/port/os.h"
#include <sys/resource.h>
#include <sys/syscall.h>
#include <limits.h>
#include <linux/futex.h>
#include <unistd.h>

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Default for unmanaged callers. The initial hint is best effort when
 * the process has no permission to promote its own threads. */
static _Thread_local unsigned xt_linux_priority = 5U;

/* Linux nice values are per thread. Keep the normal time-sharing policy:
 * denying a promotion must never prevent a media worker from starting.
 * Common KV/AT tasks request 1/2, network and framework tasks 4/5/8. */
static inline int xt_linux_nice(unsigned priority)
{
    if (priority >= 15U) return -6;
    if (priority >= 10U) return -3;
    return priority <= 2 ? 8 : 0;
}

static inline int xt_linux_prioritize(unsigned priority)
{
    int target = xt_linux_nice(priority);
    int saved = errno;
    errno = 0;
    int current = getpriority(PRIO_PROCESS, 0);
    int rc = 0;
    if (errno || (current != target && !(target > 0 && current > target))) {
        rc = setpriority(PRIO_PROCESS, 0, target);
    }
    errno = saved;
    return rc;
}

struct xiaotai_posix_task;

/* The system's kernel objects, laid over the opaque storage of xiaotai/port/os.h. */
typedef struct {
    uintptr_t token;
} posix_task_t;

typedef struct {
    pthread_mutex_t mutex;
} posix_mutex_t;

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    bool given;
} posix_signal_t;

typedef struct {
    pthread_mutex_t reader, writer;
    uint8_t *items;
    size_t item_size;
    uint32_t depth, head, tail;
    _Atomic uint32_t count;
} posix_queue_t;
_Static_assert(sizeof(((posix_queue_t *)0)->count) == sizeof(uint32_t) &&
               _Alignof(_Atomic uint32_t) >= 4, "Linux futex needs an aligned 32-bit counter");

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    _Atomic uint32_t bits;
} posix_events_t;

typedef struct {
    atomic_flag held;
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

static _Thread_local struct xiaotai_posix_task *s_current;
/* Native thread IDs, stack addresses and TLS storage can all be recycled.
 * Publish an opaque token only while its record is live. Notification and
 * unlink use the same short lock, so a late sender cannot touch freed TLS. */
static pthread_mutex_t s_records_lock = PTHREAD_MUTEX_INITIALIZER;
static struct xiaotai_posix_task *s_records;
static uintptr_t s_token;
static pthread_key_t s_identity;
static pthread_once_t s_identity_once = PTHREAD_ONCE_INIT;
static int s_identity_error;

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

static bool wait_pair_init(pthread_mutex_t *mutex, pthread_cond_t *cond)
{
    if (pthread_mutex_init(mutex, NULL)) return false;
    pthread_condattr_t attr;
    int rc = pthread_condattr_init(&attr);
    if (!rc) {
        rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        if (!rc) rc = pthread_cond_init(cond, &attr);
        pthread_condattr_destroy(&attr);
    }
    if (rc) pthread_mutex_destroy(mutex);
    return !rc;
}

/* Poll, finite and indefinite waits all use the same acquisition policy.
 * The caller owns the lock before and after a condition wait. */
static bool lock_by(pthread_mutex_t *lock, uint32_t timeout_ms, struct timespec *until);

static bool wait_more(pthread_cond_t *cond, pthread_mutex_t *lock,
                      uint32_t timeout_ms, const struct timespec *until)
{
    if (!timeout_ms) return false;
    if (timeout_ms == XIAOTAI_WAIT_FOREVER) return pthread_cond_wait(cond, lock) == 0;
    return pthread_cond_timedwait(cond, lock, until) == 0;
}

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

static void retire_record(void *argument)
{
    struct xiaotai_posix_task *task = argument;
    if (task->entry) dispose_managed(task);
    else unlink_record(task);
}

static void identity_key(void)
{
    s_identity_error = pthread_key_create(&s_identity, retire_record);
}

static void *task_main(void *argument)
{
    struct xiaotai_posix_task *task = argument;
    s_current = task;
    xt_linux_priority = task->priority;
    (void)xt_linux_prioritize(xt_linux_priority);
    /* A TLS destructor covers ordinary return and xiaotai_task_exit alike.
     * If this thread cannot allocate a key slot, retire explicitly instead. */
    const int no_key = pthread_setspecific(s_identity, task);
    task->entry(task->arg);
    if (no_key) dispose_managed(task);
    return NULL;
}

xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task_)
{
    posix_task_t *task = POSIX(task, task_);
    if (!config || !config->entry || !config->name || config->stack_bytes == 0 || !task ||
        (config->stack != XIAOTAI_MEM_INTERNAL && config->stack != XIAOTAI_MEM_BULK)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (pthread_once(&s_identity_once, identity_key) || s_identity_error) return XIAOTAI_ERR_NO_MEM;
    struct xiaotai_posix_task *created = calloc(1, sizeof(*created));
    if (!created) return XIAOTAI_ERR_NO_MEM;
    created->entry = config->entry;
    created->priority = config->priority;
    created->arg = config->arg;
    snprintf(created->name, sizeof(created->name), "%s", config->name);
    if (!wait_pair_init(&created->mutex, &created->changed)) {
        free(created);
        return XIAOTAI_FAIL;
    }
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
        result = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (!result) result = pthread_attr_setstacksize(&attr, stack);
        if (!result) result = pthread_create(&thread, &attr, task_main, created);
        pthread_attr_destroy(&attr);
    }
    if (result) {
        task->token = 0;
        dispose_managed(created);
        return XIAOTAI_ERR_NO_MEM;
    }
    /* task_main can already have finished and freed its argument. */
    return XIAOTAI_OK;
}

void xiaotai_task_exit(void)
{
    if (s_current && !pthread_getspecific(s_identity)) retire_record(s_current);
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
        if (pthread_once(&s_identity_once, identity_key) || s_identity_error)
            return XIAOTAI_ERR_NO_MEM;
        if (!wait_pair_init(&caller.mutex, &caller.changed)) return XIAOTAI_FAIL;
        if (!publish_record(&caller) || pthread_setspecific(s_identity, &caller)) {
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
        /* A native thread must borrow its identity before receiving notifications. */
        if (timeout_ms && timeout_ms != XIAOTAI_WAIT_FOREVER) xiaotai_delay_ms(timeout_ms);
        return false;
    }
    struct timespec until;
    if (!lock_by(&task->mutex, timeout_ms, &until)) return false;
    while (!task->notified && wait_more(&task->changed, &task->mutex, timeout_ms, &until)) {
    }
    const bool notified = task->notified;
    task->notified = false;
    pthread_mutex_unlock(&task->mutex);
    return notified;
}

xiaotai_err_t xiaotai_mutex_init(xiaotai_mutex_t *mutex_)
{
    posix_mutex_t *mutex = POSIX(mutex, mutex_);
    if (!mutex) return XIAOTAI_ERR_INVALID_ARG;
    pthread_mutexattr_t attr;
    if (pthread_mutexattr_init(&attr)) return XIAOTAI_FAIL;
    int rc = pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
#if defined(_POSIX_THREAD_PRIO_INHERIT) && _POSIX_THREAD_PRIO_INHERIT >= 0
    if (!rc) {
        rc = pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
        if (rc == ENOTSUP) rc = 0; /* the default protocol is still in force */
    }
#endif
    if (!rc) {
        rc = pthread_mutex_init(&mutex->mutex, &attr);
#if defined(_POSIX_THREAD_PRIO_INHERIT) && _POSIX_THREAD_PRIO_INHERIT >= 0
        /* Some kernels reject PI only when initializing the mutex. */
        if (rc == ENOTSUP && !pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_NONE))
            rc = pthread_mutex_init(&mutex->mutex, &attr);
#endif
    }
    pthread_mutexattr_destroy(&attr);
    return rc ? XIAOTAI_FAIL : XIAOTAI_OK;
}

/* uClibc lacks pthread_mutex_clocklock. Use the same monotonic endpoint
 * for acquiring the mutex and for subsequent condition waits. Never take
 * a sleeping lock or enter a condition wait in a poll. */
static bool lock_until(pthread_mutex_t *lock, uint32_t timeout_ms, const struct timespec *until)
{
    if (!timeout_ms) return pthread_mutex_trylock(lock) == 0;
    if (timeout_ms == XIAOTAI_WAIT_FOREVER) return pthread_mutex_lock(lock) == 0;
#if defined(__GLIBC_PREREQ) && !defined(__UCLIBC__)
#if __GLIBC_PREREQ(2, 30)
    /* Keep kernel priority inheritance while waiting on a contended PI mutex. */
    return pthread_mutex_clocklock(lock, CLOCK_MONOTONIC, until) == 0;
#endif
#endif
    for (;;) {
        int rc = pthread_mutex_trylock(lock);
        if (!rc) return true;
        if (rc != EBUSY) return false;
        struct timespec now;
        if (clock_gettime(CLOCK_MONOTONIC, &now)) return false;
        int64_t remaining = ((int64_t)until->tv_sec - now.tv_sec) * INT64_C(1000000000)
                            + until->tv_nsec - now.tv_nsec;
        if (remaining <= 0) return false;
        struct timespec pause = {.tv_nsec = remaining < 1000000 ? (long)remaining : 1000000};
        if (nanosleep(&pause, NULL) && errno != EINTR) return false;
        /* Try once after sleeping, even on the last tick. Only a further
         * sleep requires time remaining on the original deadline. */
    }
}

static bool lock_by(pthread_mutex_t *lock, uint32_t timeout_ms, struct timespec *until)
{
    if (timeout_ms && timeout_ms != XIAOTAI_WAIT_FOREVER) *until = deadline(timeout_ms);
    return lock_until(lock, timeout_ms, until);
}

bool xiaotai_mutex_lock(xiaotai_mutex_t *mutex_, uint32_t timeout_ms)
{
    struct timespec until;
    return lock_by(&POSIX(mutex, mutex_)->mutex, timeout_ms, &until);
}

void xiaotai_mutex_unlock(xiaotai_mutex_t *mutex_)
{
    /* ERRORCHECK keeps a non-owner from releasing the lock. */
    (void)pthread_mutex_unlock(&POSIX(mutex, mutex_)->mutex);
}

void xiaotai_mutex_deinit(xiaotai_mutex_t *mutex_)
{
    if (mutex_) pthread_mutex_destroy(&POSIX(mutex, mutex_)->mutex);
}

xiaotai_err_t xiaotai_signal_init(xiaotai_signal_t *signal_)
{
    posix_signal_t *signal = POSIX(signal, signal_);
    if (!signal) return XIAOTAI_ERR_INVALID_ARG;
    memset(signal, 0, sizeof(*signal));
    if (!wait_pair_init(&signal->mutex, &signal->changed)) return XIAOTAI_FAIL;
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
    struct timespec until;
    if (!lock_by(&signal->mutex, timeout_ms, &until)) return false;
    while (!signal->given && wait_more(&signal->changed, &signal->mutex, timeout_ms, &until)) {
    }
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
    if (!queue || !depth || !item_size || depth > UINT32_MAX || depth > SIZE_MAX / item_size)
        return XIAOTAI_ERR_INVALID_ARG;
    memset(queue, 0, sizeof(*queue));
    queue->items = xiaotai_mem_alloc(storage, depth * item_size);
    if (!queue->items) return XIAOTAI_ERR_NO_MEM;
    queue->depth = depth;
    queue->item_size = item_size;
    atomic_init(&queue->count, 0);
    if (!pthread_mutex_init(&queue->reader, NULL)) {
        if (!pthread_mutex_init(&queue->writer, NULL)) return XIAOTAI_OK;
        pthread_mutex_destroy(&queue->reader);
    }
    xiaotai_mem_free(queue->items);
    queue->items = NULL;
    return XIAOTAI_FAIL;
}

/* A polling producer must not lose an available slot to a consumer that
 * is copying a different slot or going to sleep. Each end owns one index.
 * Publish after the copy and retire after the wipe, via the atomic count.
 * Only reset and overwrite take both locks, always reader before writer. */
static void queue_wake(posix_queue_t *q)
{
    /* Both ends wait on the same word. Wake all on boundary transitions
     * so the kernel cannot select only waiters from the wrong end. */
    syscall(SYS_futex, &q->count, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
}

/* Compare and sleep atomically after releasing the endpoint lock. A change
 * before the syscall yields EAGAIN. Retry with the original monotonic limit. */
static bool queue_wait(posix_queue_t *q, uint32_t expected, uint32_t timeout_ms,
                       const struct timespec *until)
{
    if (!timeout_ms) return false;
    const struct timespec *end = timeout_ms == XIAOTAI_WAIT_FOREVER ? NULL : until;
#if defined(SYS_futex_time64) && __SIZEOF_LONG__ == 4
    if (end && sizeof(time_t) > sizeof(long)) {
        /* A 32-bit libc timespec can contain padding next to tv_nsec. */
        int64_t stamp[2] = {end->tv_sec, end->tv_nsec};
        long rc = syscall(SYS_futex_time64, &q->count, FUTEX_WAIT_BITSET_PRIVATE,
                          expected, stamp, NULL, FUTEX_BITSET_MATCH_ANY);
        if (!rc || errno == EAGAIN || errno == EINTR) return true;
        if (errno != ENOSYS || stamp[0] > INT32_MAX) return false;
        long legacy[2] = {(long)stamp[0], (long)stamp[1]};
        rc = syscall(SYS_futex, &q->count, FUTEX_WAIT_BITSET_PRIVATE, expected,
                     legacy, NULL, FUTEX_BITSET_MATCH_ANY);
        return !rc || errno == EAGAIN || errno == EINTR;
    }
#endif
    long rc = syscall(SYS_futex, &q->count, FUTEX_WAIT_BITSET_PRIVATE, expected,
                      end, NULL, FUTEX_BITSET_MATCH_ANY);
    return !rc || errno == EAGAIN || errno == EINTR;
}

bool xiaotai_queue_send(xiaotai_queue_t *queue_, const void *item, uint32_t timeout_ms)
{
    posix_queue_t *q = POSIX(queue, queue_);
    struct timespec until;
    if (!lock_by(&q->writer, timeout_ms, &until)) return false;
    while (atomic_load(&q->count) == q->depth) {
        pthread_mutex_unlock(&q->writer);
        if (!queue_wait(q, q->depth, timeout_ms, &until) ||
            !lock_until(&q->writer, timeout_ms, &until)) return false;
    }
    memcpy(q->items + q->tail * q->item_size, item, q->item_size);
    q->tail = (q->tail + 1) % q->depth;
    /* An awakened reader may immediately post back to this same queue.
     * Release the producer lock before letting that task preempt us. */
    const bool wake = !atomic_fetch_add(&q->count, 1);
    pthread_mutex_unlock(&q->writer);
    if (wake) queue_wake(q);
    return true;
}

void xiaotai_queue_overwrite(xiaotai_queue_t *queue_, const void *item)
{
    posix_queue_t *q = POSIX(queue, queue_);
    pthread_mutex_lock(&q->reader);
    pthread_mutex_lock(&q->writer);
    memcpy(q->items, item, q->item_size);
    const bool wake = !atomic_load(&q->count);
    if (wake) atomic_store(&q->count, 1);
    pthread_mutex_unlock(&q->writer);
    pthread_mutex_unlock(&q->reader);
    if (wake) queue_wake(q);
}

bool xiaotai_queue_receive(xiaotai_queue_t *queue_, void *item, uint32_t timeout_ms)
{
    posix_queue_t *q = POSIX(queue, queue_);
    struct timespec until;
    if (!lock_by(&q->reader, timeout_ms, &until)) return false;
    while (!atomic_load(&q->count)) {
        pthread_mutex_unlock(&q->reader);
        if (!queue_wait(q, 0, timeout_ms, &until) ||
            !lock_until(&q->reader, timeout_ms, &until)) return false;
    }
    uint8_t *slot = q->items + q->head * q->item_size;
    memcpy(item, slot, q->item_size);
    /* Credentials must not linger in a vacant ring slot. */
    memset(slot, 0, q->item_size);
    q->head = (q->head + 1) % q->depth;
    const bool wake = atomic_fetch_sub(&q->count, 1) == q->depth;
    pthread_mutex_unlock(&q->reader);
    if (wake) queue_wake(q);
    return true;
}

size_t xiaotai_queue_count(xiaotai_queue_t *queue_)
{
    return atomic_load(&POSIX(queue, queue_)->count);
}

void xiaotai_queue_reset(xiaotai_queue_t *queue_)
{
    posix_queue_t *q = POSIX(queue, queue_);
    pthread_mutex_lock(&q->reader);
    pthread_mutex_lock(&q->writer);
    memset(q->items, 0, q->depth * q->item_size);
    q->head = q->tail = 0;
    atomic_store(&q->count, 0);
    pthread_mutex_unlock(&q->writer);
    pthread_mutex_unlock(&q->reader);
    queue_wake(q);
}

void xiaotai_queue_deinit(xiaotai_queue_t *queue_)
{
    posix_queue_t *queue = POSIX(queue, queue_);
    if (!queue || !queue->items) return;
    volatile uint8_t *p = queue->items;
    if (p) for (size_t n = queue->depth * queue->item_size; n; --n) *p++ = 0;
    xiaotai_mem_free(queue->items);
    queue->items = NULL;
    pthread_mutex_destroy(&queue->writer);
    pthread_mutex_destroy(&queue->reader);
}

#ifndef XIAOTAI_PORT_EVENTS_FALLBACK
xiaotai_err_t xiaotai_events_init(xiaotai_events_t *events_)
{
    posix_events_t *events = POSIX(events, events_);
    if (!events) return XIAOTAI_ERR_INVALID_ARG;
    atomic_init(&events->bits, 0U);
    if (!wait_pair_init(&events->mutex, &events->changed)) return XIAOTAI_FAIL;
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
    return atomic_load(&events->bits);
}

uint32_t xiaotai_events_wait(xiaotai_events_t *events_, uint32_t bits, bool all, bool clear, uint32_t timeout_ms)
{
    posix_events_t *events = POSIX(events, events_);
    struct timespec until;
    const bool locked = lock_by(&events->mutex, timeout_ms, &until);
    bool waiting = locked && timeout_ms != 0;
    uint32_t seen;
    for (;;) {
        /* Even if the producer owns the lock at timeout, return the actual
         * snapshot. Consume matched bits exactly once against other waiters. */
        seen = atomic_load(&events->bits);
        if (all ? (seen & bits) == bits : (seen & bits) != 0) {
            if (!clear || atomic_compare_exchange_strong(&events->bits, &seen, seen & ~bits)) break;
        } else {
            if (!waiting) break;
            waiting = wait_more(&events->changed, &events->mutex, timeout_ms, &until);
        }
    }
    if (locked) pthread_mutex_unlock(&events->mutex);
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
    *lock = (posix_critical_t){.held = ATOMIC_FLAG_INIT};
}

void xiaotai_critical_enter(xiaotai_critical_t *lock_)
{
    posix_critical_t *lock = POSIX(critical, lock_);
    while (atomic_flag_test_and_set_explicit(&lock->held, memory_order_acquire)) {
    }
}

void xiaotai_critical_exit(xiaotai_critical_t *lock_)
{
    posix_critical_t *lock = POSIX(critical, lock_);
    atomic_flag_clear_explicit(&lock->held, memory_order_release);
}
