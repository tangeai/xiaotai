// SPDX-License-Identifier: MIT
/* Keep BR28's bool typedef ahead of stdbool.h. */
#ifdef XIAOTAI_BYLE_SYNC_SDK_HEADER
#include XIAOTAI_BYLE_SYNC_SDK_HEADER
#else
#include "os/os_api.h"
#include "system/spinlock.h"
#endif

#include "xiaotai/port/os.h"
#include "time_internal.h"
#include <string.h>

#define CHECK_STORAGE(type, handle) \
    _Static_assert(sizeof(type) <= sizeof(handle), "storage: " #type); \
    _Static_assert(_Alignof(type) <= _Alignof(handle), "alignment: " #type)

CHECK_STORAGE(spinlock_t, xiaotai_critical_t);
CHECK_STORAGE(OS_EVENT, xiaotai_mutex_t);

bool xiaotai_in_isr(void) { return is_cpu_int_nesting() != 0; }

void xiaotai_critical_init(xiaotai_critical_t *lock)
{
    spin_lock_init((spinlock_t *)lock);
}

void xiaotai_critical_enter(xiaotai_critical_t *lock)
{
    spin_lock((spinlock_t *)lock);
}

void xiaotai_critical_exit(xiaotai_critical_t *lock)
{
    spin_unlock((spinlock_t *)lock);
}

typedef enum { BYLE_NO_TASK, BYLE_MUTEX_OWNER, BYLE_OTHER_TASK } mutex_caller_t;

static mutex_caller_t mutex_caller(OS_EVENT *m)
{
    uCOS_ENTER_CRITICAL();
    void *task = OSTCBCur[OS_CPU_ID];
    mutex_caller_t caller = BYLE_NO_TASK;
    if (task) caller = m->OSEventPtr == task ? BYLE_MUTEX_OWNER : BYLE_OTHER_TASK;
    uCOS_EXIT_CRITICAL();
    return caller;
}

/* Accept has already assigned the owner and saved its priority. If the
 * same-owner Pend fails, undo the acquisition through the SDK's normal
 * release path. BR28 Post decrements before checking for zero, so it
 * cannot release an accepted mutex with a still-zero nesting count. */
static void undo_accept(OS_EVENT *m)
{
    uCOS_ENTER_CRITICAL();
    void *task = OSTCBCur[OS_CPU_ID];
    bool mine = task && m->OSEventPtr == task;
    if (mine && !m->OSMutex.OwnerNestingCtr) m->OSMutex.OwnerNestingCtr = 1;
    uCOS_EXIT_CRITICAL();
    if (mine) (void)OSMutexPost(m);
}

static bool mutex_until(OS_EVENT *m, int64_t deadline)
{
    /* OSInit sets one bit per core. Until OSStart clears both, the
     * pinned Pend/Post paths return success without touching the object. */
    if (OSRunning || xiaotai_in_isr() || mutex_caller(m) != BYLE_OTHER_TASK) return false;
    for (;;) {
        byle_wait_t wait = byle_wait_next(deadline);
        if (wait.kind == BYLE_EXPIRED) return false;
        if (wait.kind == BYLE_POLL) {
            /* In the pinned SDK os_mutex_pend(-1) returns 0 on both busy
             * and success. Accept returns 1 only when it assigns ownership,
             * but leaves nesting at zero. The same-owner Pend path increments
             * it without sleeping, so exactly one Post will release it. */
            if (OSMutexAccept(m) != 1) return false;
            if (OSMutexPend(m, 1) == OS_NO_ERR) return true;
            undo_accept(m);
            return false;
        }
        int rc = OSMutexPend(m, wait.ticks); /* 0 only for forever */
        if (rc != OS_TIMEOUT || wait.kind != BYLE_TIMED) return rc == OS_NO_ERR;
    }
}

static bool mutex_create(OS_EVENT *m)
{
    /* OSMutexCreate does not initialize the nesting word. */
    memset(m, 0, sizeof(*m));
    return OSMutexCreate(m) == OS_NO_ERR;
}

xiaotai_err_t xiaotai_mutex_init(xiaotai_mutex_t *mutex)
{
    if (!mutex) return XIAOTAI_ERR_INVALID_ARG;
    return mutex_create((OS_EVENT *)mutex) ? XIAOTAI_OK : XIAOTAI_FAIL;
}

bool xiaotai_mutex_lock(xiaotai_mutex_t *mutex, uint32_t timeout_ms)
{
    return mutex && mutex_until((OS_EVENT *)mutex, byle_wait_deadline(timeout_ms));
}

void xiaotai_mutex_unlock(xiaotai_mutex_t *mutex)
{
    OS_EVENT *m = (OS_EVENT *)mutex;
    if (m && !OSRunning && !xiaotai_in_isr() && mutex_caller(m) == BYLE_MUTEX_OWNER) (void)OSMutexPost(m);
}

void xiaotai_mutex_deinit(xiaotai_mutex_t *mutex)
{
    if (mutex) (void)OSMutexDel((OS_EVENT *)mutex, OS_DEL_NO_PEND);
}

/* The semaphore only wakes sleepers. A poll can take
 * a signal before an awakened task runs. Reserve at most one outstanding
 * post per sleeper and recheck the level after each wake or timeout. */
typedef struct {
    OS_EVENT sem;
    spinlock_t lock;
    unsigned sleepers, posts;
    bool ready;
} condition_t;
CHECK_STORAGE(condition_t, xiaotai_signal_t);

static bool condition_init(condition_t *c, bool ready)
{
    spin_lock_init(&c->lock);
    c->ready = ready;
    c->sleepers = c->posts = 0;
    memset(&c->sem, 0, sizeof(c->sem));
    return OSSemCreate(&c->sem, 0) == OS_NO_ERR;
}

static unsigned condition_update(condition_t *c, bool ready, bool broadcast)
{
    unsigned n = 0;
    spin_lock(&c->lock);
    if (ready && !c->ready && c->sleepers > c->posts) {
        n = broadcast ? c->sleepers - c->posts : 1;
        c->posts += n;
    }
    c->ready = ready;
    spin_unlock(&c->lock);
    return n;
}

/* Posting can preempt this task. Drop both the condition spin lock and
 * any enclosing queue mutex before publishing the reserved wakeups. */
static void condition_post(condition_t *c, unsigned n)
{
    while (n) {
        (void)OSSemPost(&c->sem);
        --n;
    }
}

static bool condition_wait(condition_t *c, int64_t deadline, bool consume)
{
    if (OSRunning || xiaotai_in_isr()) return false;
    spin_lock(&c->lock);
    while (!c->ready) {
        byle_wait_t wait = byle_wait_next(deadline);
        if (wait.kind == BYLE_POLL || wait.kind == BYLE_EXPIRED) break;
        ++c->sleepers;
        spin_unlock(&c->lock);
        int rc = OSSemPend(&c->sem, wait.ticks);
        spin_lock(&c->lock);
        --c->sleepers;
        if (rc == OS_NO_ERR) --c->posts;
        else if (rc != OS_TIMEOUT) break;
    }
    bool ready = c->ready;
    if (consume) c->ready = false;
    spin_unlock(&c->lock);
    return ready;
}

xiaotai_err_t xiaotai_signal_init(xiaotai_signal_t *signal)
{
    if (!signal) return XIAOTAI_ERR_INVALID_ARG;
    return condition_init((condition_t *)signal, false) ? XIAOTAI_OK : XIAOTAI_FAIL;
}

void xiaotai_signal_give(xiaotai_signal_t *signal)
{
    if (!signal) return;
    condition_t *c = (condition_t *)signal;
    condition_post(c, condition_update(c, true, false));
}

void xiaotai_signal_give_from_isr(xiaotai_signal_t *signal)
{
    xiaotai_signal_give(signal);
}

bool xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t timeout_ms)
{
    return signal && condition_wait((condition_t *)signal, byle_wait_deadline(timeout_ms), true);
}

void xiaotai_signal_deinit(xiaotai_signal_t *signal)
{
    if (signal) (void)OSSemDel(&((condition_t *)signal)->sem, OS_DEL_NO_PEND);
}

/* Copy items under a priority-inheriting mutex, with interrupts enabled.
 * Conditions let a blocked sender/receiver drop the mutex while it waits. */
typedef struct {
    OS_EVENT mutex;
    condition_t readable, writable;
    unsigned char *items;
    size_t depth, size, head, tail, count;
} queue_t;
CHECK_STORAGE(queue_t, xiaotai_queue_t);

xiaotai_err_t xiaotai_queue_init(xiaotai_queue_t *queue, size_t depth, size_t item_size,
                                 xiaotai_mem_kind_t storage)
{
    if (!queue || !depth || !item_size || depth > SIZE_MAX / item_size)
        return XIAOTAI_ERR_INVALID_ARG;
    queue_t *q = (queue_t *)queue;
    memset(q, 0, sizeof(*q));
    q->items = xiaotai_mem_alloc(storage, depth * item_size);
    if (!q->items) return XIAOTAI_ERR_NO_MEM;
    q->depth = depth;
    q->size = item_size;
    if (!mutex_create(&q->mutex)) goto release_buffer;
    if (!condition_init(&q->readable, false)) goto release_mutex;
    if (!condition_init(&q->writable, true)) goto release_readable;
    return XIAOTAI_OK;

release_readable:
    (void)OSSemDel(&q->readable.sem, OS_DEL_NO_PEND);
release_mutex:
    (void)OSMutexDel(&q->mutex, OS_DEL_NO_PEND);
release_buffer:
    xiaotai_mem_free(q->items);
    q->items = NULL;
    return XIAOTAI_FAIL;
}

static void queue_publish(queue_t *q)
{
    unsigned readers = condition_update(&q->readable, q->count != 0, true);
    unsigned writers = condition_update(&q->writable, q->count < q->depth, true);
    (void)OSMutexPost(&q->mutex);
    condition_post(&q->readable, readers);
    condition_post(&q->writable, writers);
}

static bool transfer(queue_t *q, const void *src, void *dst, uint32_t timeout_ms)
{
    int64_t deadline = byle_wait_deadline(timeout_ms);
    condition_t *changed = src ? &q->writable : &q->readable;
    /* A zero timeout polls for an item or slot. Serialize the short
     * copy/count operation just like count/reset, then decide under the
     * mutex. Contention alone must never look like an empty/full queue. */
    while (!timeout_ms || condition_wait(changed, deadline, false)) {
        if (!mutex_until(&q->mutex, timeout_ms ? deadline : INT64_MAX)) return false;
        if (src && q->count < q->depth) {
            memcpy(q->items + q->tail * q->size, src, q->size);
            if (++q->tail == q->depth) q->tail = 0;
            ++q->count;
        } else if (dst && q->count) {
            memcpy(dst, q->items + q->head * q->size, q->size);
            if (++q->head == q->depth) q->head = 0;
            --q->count;
        } else {
            /* A competing task got there first. Never restart the timeout. */
            (void)OSMutexPost(&q->mutex);
            if (!timeout_ms) return false;
            continue;
        }
        queue_publish(q);
        return true;
    }
    return false;
}

bool xiaotai_queue_send(xiaotai_queue_t *queue, const void *item, uint32_t timeout_ms)
{
    return queue && item && transfer((queue_t *)queue, item, NULL, timeout_ms);
}

bool xiaotai_queue_receive(xiaotai_queue_t *queue, void *item, uint32_t timeout_ms)
{
    return queue && item && transfer((queue_t *)queue, NULL, item, timeout_ms);
}

void xiaotai_queue_overwrite(xiaotai_queue_t *queue, const void *item)
{
    queue_t *q = (queue_t *)queue;
    if (!q || !item || q->depth != 1 || !mutex_until(&q->mutex, INT64_MAX)) return;
    memcpy(q->items, item, q->size);
    q->count = 1;
    queue_publish(q);
}

size_t xiaotai_queue_count(xiaotai_queue_t *queue)
{
    queue_t *q = (queue_t *)queue;
    if (!q || !mutex_until(&q->mutex, INT64_MAX)) return 0;
    size_t n = q->count;
    (void)OSMutexPost(&q->mutex);
    return n;
}

void xiaotai_queue_reset(xiaotai_queue_t *queue)
{
    queue_t *q = (queue_t *)queue;
    if (!q || !mutex_until(&q->mutex, INT64_MAX)) return;
    q->head = q->tail = q->count = 0;
    queue_publish(q);
}

void xiaotai_queue_deinit(xiaotai_queue_t *queue)
{
    queue_t *q = (queue_t *)queue;
    if (!q || !q->items) return;
    (void)OSSemDel(&q->writable.sem, OS_DEL_NO_PEND);
    (void)OSSemDel(&q->readable.sem, OS_DEL_NO_PEND);
    (void)OSMutexDel(&q->mutex, OS_DEL_NO_PEND);
    xiaotai_mem_free(q->items);
    q->items = NULL;
}

/* Native flag waits only return the matching mask. Capture all 24 bits
 * before consuming any, including when several tasks match the same set. */
#define EVENT_MASK UINT32_C(0x00ffffff)

typedef struct event_waiter {
    struct event_waiter *next;
    OS_EVENT sem;
    uint32_t mask, seen;
    bool all, clear;
} event_waiter_t;

typedef struct {
    spinlock_t lock;
    uint32_t bits;
    event_waiter_t *waiting;
} events_t;
CHECK_STORAGE(events_t, xiaotai_events_t);

static bool matches(uint32_t bits, uint32_t mask, bool all)
{
    return all ? (bits & mask) == mask : (bits & mask) != 0;
}

xiaotai_err_t xiaotai_events_init(xiaotai_events_t *events)
{
    if (!events) return XIAOTAI_ERR_INVALID_ARG;
    events_t *e = (events_t *)events;
    spin_lock_init(&e->lock);
    e->bits = 0;
    e->waiting = NULL;
    return XIAOTAI_OK;
}

void xiaotai_events_set(xiaotai_events_t *events, uint32_t bits)
{
    if (!events) return;
    events_t *e = (events_t *)events;
    event_waiter_t *ready = NULL;
    uint32_t consumed = 0;
    spin_lock(&e->lock);
    e->bits |= bits & EVENT_MASK;
    event_waiter_t **link = &e->waiting;
    while (*link) {
        event_waiter_t *w = *link;
        if (!matches(e->bits, w->mask, w->all)) {
            link = &w->next;
            continue;
        }
        w->seen = e->bits;
        if (w->clear) consumed |= w->mask;
        *link = w->next;
        w->next = ready;
        ready = w;
    }
    e->bits &= ~consumed;
    spin_unlock(&e->lock);
    while (ready) {
        event_waiter_t *w = ready;
        ready = w->next;
        (void)OSSemPost(&w->sem); /* No further access to this stack node. */
    }
}

void xiaotai_events_clear(xiaotai_events_t *events, uint32_t bits)
{
    if (!events) return;
    events_t *e = (events_t *)events;
    spin_lock(&e->lock);
    e->bits &= ~bits;
    spin_unlock(&e->lock);
}

uint32_t xiaotai_events_get(xiaotai_events_t *events)
{
    if (!events) return 0;
    events_t *e = (events_t *)events;
    spin_lock(&e->lock);
    uint32_t snapshot = e->bits;
    spin_unlock(&e->lock);
    return snapshot;
}

uint32_t xiaotai_events_wait(xiaotai_events_t *events, uint32_t bits, bool all, bool clear,
                             uint32_t timeout_ms)
{
    if (!events) return 0;
    events_t *e = (events_t *)events;
    int64_t deadline = byle_wait_deadline(timeout_ms);
    bits &= EVENT_MASK;
    if (!bits || OSRunning || xiaotai_in_isr()) return xiaotai_events_get(events);
    event_waiter_t w = {.mask = bits, .all = all, .clear = clear};
    bool can_wait = timeout_ms && OSSemCreate(&w.sem, 0) == OS_NO_ERR;

    spin_lock(&e->lock);
    uint32_t snapshot = e->bits;
    bool met = matches(snapshot, bits, all);
    if (met && clear) e->bits &= ~bits;
    if (!met && can_wait) {
        w.next = e->waiting;
        e->waiting = &w;
    }
    spin_unlock(&e->lock);
    if (!can_wait) return snapshot;
    if (!met) {
        bool delivered = false;
        for (;;) {
            byle_wait_t wait = byle_wait_next(deadline);
            if (wait.kind == BYLE_EXPIRED) break;
            int rc = OSSemPend(&w.sem, wait.ticks);
            if (rc == OS_NO_ERR) {
                delivered = true;
                break;
            }
            if (rc != OS_TIMEOUT) break;
        }
        if (!delivered) {
            /* Cancel under the same lock as set. If already detached, the
             * match won the race. Finish that committed handoff before
             * reclaiming the stack node, even at the timeout boundary. */
            spin_lock(&e->lock);
            event_waiter_t **link = &e->waiting;
            while (*link && *link != &w) link = &(*link)->next;
            bool cancelled = *link != NULL;
            if (cancelled) *link = w.next;
            snapshot = e->bits;
            spin_unlock(&e->lock);
            if (!cancelled) {
                (void)OSSemPend(&w.sem, 0);
                delivered = true;
            }
        }
        if (delivered) snapshot = w.seen;
    }
    (void)OSSemDel(&w.sem, OS_DEL_NO_PEND);
    return snapshot;
}

void xiaotai_events_deinit(xiaotai_events_t *events)
{
    /* Only a spin lock and value storage survive between calls. */
    (void)events;
}
