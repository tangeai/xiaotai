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
static int first = 41, popped;
static atomic_bool copying, released, expired;
static _Thread_local bool observe;
static _Thread_local unsigned sleeping_locks, condition_waits;

void *__real_memcpy(void *, const void *, size_t);
void *__wrap_memcpy(void *dst, const void *src, size_t count)
{
    if (src == &first || dst == &popped) {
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
    int64_t start = xiaotai_time_us();
    assert(!xiaotai_queue_send(&queue, &second, 15));
    assert(xiaotai_time_us() - start >= 15000 && !sleeping_locks && !condition_waits);
    assert(xiaotai_queue_receive(&queue, &out, 0) && out == first);
    assert(xiaotai_queue_receive(&queue, &out, 0) && out == second);
    observe = false;
    xiaotai_queue_deinit(&queue);
}
static void *consumer(void *unused)
{
    (void)unused;
    assert(xiaotai_queue_receive(&queue, &popped, XIAOTAI_WAIT_FOREVER));
    return NULL;
}

/* A command behind an active dequeue must fit in the other slot, even if
 * the consumer is preempted. A stalled producer still owns its write slot. */
static void check_consumer(void)
{
    int a = 51, b = 52, out = -1;
    assert(!xiaotai_queue_init(&queue, 2, sizeof(int), XIAOTAI_MEM_INTERNAL));
    assert(xiaotai_queue_send(&queue, &a, 0));
    copying = released = expired = false;
    pthread_t reader;
    assert(!pthread_create(&reader, NULL, consumer, NULL));
    for (unsigned i = 0; !copying && i < 1500; ++i) xiaotai_delay_ms(1);
    assert(copying);
    sleeping_locks = condition_waits = 0;
    observe = true;
    assert(xiaotai_queue_send(&queue, &b, 0));
    assert(!xiaotai_queue_send(&queue, &a, 0));
    assert(!sleeping_locks && !condition_waits && !expired);
    observe = false;
    released = true;
    assert(!pthread_join(reader, NULL));
    assert(!expired && popped == a);
    assert(xiaotai_queue_receive(&queue, &out, 0) && out == b);
    assert(!xiaotai_queue_count(&queue));
    xiaotai_queue_deinit(&queue);
}

/* A full ring must release producers on both consumption and reset. A
 * bounded send also prevents a missed wake from hanging the test runner. */
static atomic_bool sending;
static void *send_waiting(void *arg)
{
    sending = true;
    assert(xiaotai_queue_send(&queue, arg, 2000));
    return NULL;
}

static void check_full_wakeup(bool reset)
{
    int a = 81, b = 82, out = -1;
    assert(!xiaotai_queue_init(&queue, 1, sizeof(int), XIAOTAI_MEM_INTERNAL));
    assert(xiaotai_queue_send(&queue, &a, 0));
    pthread_t writer;
    sending = false;
    assert(!pthread_create(&writer, NULL, send_waiting, &b));
    for (unsigned i = 0; !sending && i < 1500; ++i) xiaotai_delay_ms(1);
    assert(sending);
    xiaotai_delay_ms(10);
    assert(xiaotai_queue_count(&queue) == 1);
    if (reset) xiaotai_queue_reset(&queue);
    else assert(xiaotai_queue_receive(&queue, &out, 1000) && out == a);
    assert(!pthread_join(writer, NULL));
    assert(xiaotai_queue_receive(&queue, &out, 0) && out == b);
    assert(!xiaotai_queue_count(&queue));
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
    check_consumer();
    check_full_wakeup(false);
    check_full_wakeup(true);
    check_waits();
    xiaotai_critical_init(&critical);
    pthread_t other;
    assert(!pthread_create(&other, NULL, increment, NULL));
    increment(NULL);
    assert(!pthread_join(other, NULL));
    assert(protected_counter == 10000);
    puts("Linux queues: polling, finite waits, blocked producer, ordered drain and critical sections passed");
}
