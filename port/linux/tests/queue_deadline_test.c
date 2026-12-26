// SPDX-License-Identifier: MIT
/* Stall an actual producer inside its slot copy. No platform-private layout
 * assumptions and no microsecond wall-clock cutoff for a scheduled thread. */
#include "xiaotai/port/os.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static xiaotai_queue_t queue;
static int first = 41;
static atomic_bool copying, released, expired;
static _Thread_local bool observe;
static _Thread_local unsigned sleeping_locks, condition_waits;

void *__real_memcpy(void *, const void *, size_t);
void *__wrap_memcpy(void *dst, const void *src, size_t count)
{
    if (src == &first) {
        copying = true;
        for (int i = 0; !released && i < 1500; ++i) xiaotai_delay_ms(2);
        if (!released) expired = true;
    }
    return __real_memcpy(dst, src, count);
}
int __real_pthread_mutex_lock(pthread_mutex_t *);
int __wrap_pthread_mutex_lock(pthread_mutex_t *lock)
{
    if (observe) ++sleeping_locks;
    return __real_pthread_mutex_lock(lock);
}
int __real_pthread_cond_timedwait(pthread_cond_t *, pthread_mutex_t *, const struct timespec *);
int __wrap_pthread_cond_timedwait(pthread_cond_t *cond, pthread_mutex_t *mutex, const struct timespec *until)
{
    if (observe) ++condition_waits;
    return __real_pthread_cond_timedwait(cond, mutex, until);
}

static void *producer(void *unused)
{
    (void)unused;
    assert(xiaotai_queue_send(&queue, &first, XIAOTAI_WAIT_FOREVER));
    return NULL;
}

static void check_queue(void)
{
    assert(!xiaotai_queue_init(&queue, 2, sizeof(int), XIAOTAI_MEM_INTERNAL));
    pthread_t writer;
    assert(!pthread_create(&writer, NULL, producer, NULL));
    for (unsigned i = 0; !copying && i < 1500; ++i) xiaotai_delay_ms(1);
    assert(copying);
    int second = 99, out = -1;
    observe = true;
    assert(!xiaotai_queue_send(&queue, &second, 0));
    assert(!xiaotai_queue_receive(&queue, &out, 0) && out == -1);
    assert(!xiaotai_queue_send(&queue, &second, 15));
    assert(!xiaotai_queue_receive(&queue, &out, 15) && out == -1);
    assert(!expired && !sleeping_locks && !condition_waits);
    released = true;
    assert(!pthread_join(writer, NULL));
    assert(xiaotai_queue_send(&queue, &second, 15));
    assert(!xiaotai_queue_send(&queue, &second, 0) && !condition_waits);
    assert(!xiaotai_queue_send(&queue, &second, 15) && condition_waits > 0);
    assert(xiaotai_queue_receive(&queue, &out, 0) && out == first);
    assert(xiaotai_queue_receive(&queue, &out, 0) && out == second);
    observe = false;
    xiaotai_queue_deinit(&queue);
}
static void check_waits(void)
{
    xiaotai_task_t self;
    xiaotai_signal_t signal;
    xiaotai_events_t events;
    assert(xiaotai_task_borrow_current(&self) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&signal) == XIAOTAI_OK);
    assert(xiaotai_events_init(&events) == XIAOTAI_OK);
    xiaotai_events_set(&events, 5);
    sleeping_locks = condition_waits = 0;
    observe = true;
    assert(!xiaotai_task_wait_notify(0));
    assert(!xiaotai_signal_take(&signal, 0));
    assert(xiaotai_events_wait(&events, 3, true, true, 0) == 5);
    assert(!sleeping_locks && !condition_waits);
    assert(!xiaotai_task_wait_notify(5));
    assert(!xiaotai_signal_take(&signal, 5));
    assert(xiaotai_events_wait(&events, 3, true, true, 5) == 5);
    assert(!sleeping_locks && condition_waits >= 3);
    observe = false;
    xiaotai_task_notify(&self);
    xiaotai_signal_give(&signal);
    assert(xiaotai_signal_take(&signal, 0) && xiaotai_task_wait_notify(0));
    assert(xiaotai_events_wait(&events, 3, false, true, 0) == 5);
    assert(xiaotai_events_get(&events) == 4);
    xiaotai_signal_deinit(&signal);
    xiaotai_events_deinit(&events);
}

static xiaotai_critical_t critical;
static unsigned protected_counter;
static void *increment(void *unused)
{
    (void)unused;
    observe = true;
    for (unsigned i = 0; i < 5000; ++i) {
        xiaotai_critical_enter(&critical);
        ++protected_counter;
        xiaotai_critical_exit(&critical);
    }
    assert(!sleeping_locks);
    observe = false;
    return NULL;
}
int main(void)
{
    check_queue();
    check_waits();
    xiaotai_critical_init(&critical);
    pthread_t other;
    assert(!pthread_create(&other, NULL, increment, NULL));
    increment(NULL);
    assert(!pthread_join(other, NULL));
    assert(protected_counter == 10000);
    puts("Linux queues: polling, finite waits, blocked producer, ordered drain and critical sections passed");
}
