// SPDX-License-Identifier: MIT
/* Run the real port with strict handle checks, binary wakeups and a bounded queue. */
#include "liot_os.h"
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

struct task {
    void (*entry)(void *);
    void *arg;
    uint8_t priority;
};
static _Thread_local liot_task_t running;
static _Thread_local struct task external;
static _Thread_local unsigned nesting;
static pthread_mutex_t guard = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local bool interrupt;
static _Thread_local uint32_t position;

bool xiaotai_in_isr(void) { return interrupt; }
void test_interrupt(bool on, uint32_t tick) { interrupt = on; position = tick; }
void liot_rtos_enter_critical(void)
{
    assert(!interrupt);
    if (!nesting++) pthread_mutex_lock(&guard);
}
void liot_rtos_exit_critical(void)
{
    assert(!interrupt && nesting);
    if (!--nesting) pthread_mutex_unlock(&guard);
}
uint32_t liot_rtos_enter_critical_from_isr(void)
{
    assert(interrupt);
    return 42;
}
void liot_rtos_exit_critical_from_isr(uint32_t saved) { assert(interrupt && saved == 42); }

uint32_t liot_rtos_get_running_time(void)
{
    if (interrupt) return position;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)t.tv_sec * 1000u + (uint32_t)t.tv_nsec / 1000000u;
}

static struct timespec deadline(uint32_t ms)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += ms / 1000;
    t.tv_nsec += (ms % 1000) * 1000000;
    if (t.tv_nsec >= 1000000000) {
        t.tv_sec++;
        t.tv_nsec -= 1000000000;
    }
    return t;
}

static void *invoke(void *arg)
{
    running = arg;
    running->entry(running->arg);
    abort();
}

int liot_rtos_task_create(liot_task_t *id, uint32_t stack, uint8_t priority, char *name,
                          void (*entry)(void *), void *arg)
{
    assert(!*id && stack && name && priority >= APP_PRIORITY_LOW && priority <= APP_PRIORITY_REALTIME);
    *id = malloc(sizeof(**id));
    **id = (struct task){entry, arg, priority};
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, invoke, *id));
    return pthread_detach(thread);
}
int liot_rtos_task_get_current_ref(liot_task_t *task)
{
    assert(!*task);
    *task = running ? running : &external;
    return 0;
}
int liot_rtos_task_change_priority(liot_task_t id, uint8_t next, uint8_t *old)
{
    *old = id->priority;
    id->priority = next;
    return 0;
}
int liot_rtos_task_delete(liot_task_t task)
{
    assert(!task && running && !nesting);
    free(running);
    running = NULL;
    pthread_exit(NULL);
}
uint32_t liot_rtos_task_get_stack_space(liot_task_t task) { assert(task); return 123; }
void liot_rtos_task_sleep_ms(uint32_t ms) { usleep(ms * 1000u); }

int liot_rtos_mutex_create(liot_mutex_t *lock)
{
    assert(!*lock);
    *lock = malloc(sizeof(**lock));
    return pthread_mutex_init(*lock, NULL);
}
int liot_rtos_mutex_lock(liot_mutex_t lock, uint32_t ms)
{
    if (!ms) return pthread_mutex_trylock(lock);
    if (ms == LIOT_WAIT_FOREVER) return pthread_mutex_lock(lock);
    struct timespec t = deadline(ms);
    return pthread_mutex_timedlock(lock, &t);
}
int liot_rtos_mutex_unlock(liot_mutex_t lock) { return pthread_mutex_unlock(lock); }
int liot_rtos_mutex_delete(liot_mutex_t lock)
{
    assert(!pthread_mutex_destroy(lock));
    free(lock);
    return 0;
}

struct channel {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    uint32_t width, depth, tail, count;
    uint8_t data[];
};

int liot_rtos_queue_create(liot_queue_t *out, uint32_t width, uint32_t depth)
{
    assert(!*out && width && depth);
    struct channel *q = *out = calloc(1, sizeof(*q) + (size_t)width * depth);
    q->width = width;
    q->depth = depth;
    pthread_cond_init(&q->changed, NULL);
    return pthread_mutex_init(&q->lock, NULL);
}
static int transfer(struct channel *q, void *item, unsigned width, uint32_t ms, bool put)
{
    assert(width == q->width);
    struct timespec t = deadline(ms);
    pthread_mutex_lock(&q->lock);
    int status = 0;
    while (!status && (put ? q->count == q->depth : !q->count)) {
        if (!ms) status = -1;
        else if (ms == LIOT_WAIT_FOREVER) status = pthread_cond_wait(&q->changed, &q->lock);
        else status = pthread_cond_timedwait(&q->changed, &q->lock, &t);
    }
    if (!status) {
        if (put) {
            unsigned head = (q->tail + q->count) % q->depth;
            memcpy(q->data + width * head, item, width);
            q->count++;
        } else {
            memcpy(item, q->data + width * q->tail, width);
            q->tail = (q->tail + 1) % q->depth;
            q->count--;
        }
        pthread_cond_broadcast(&q->changed);
    }
    pthread_mutex_unlock(&q->lock);
    return status;
}
int liot_rtos_queue_wait(liot_queue_t q, void *item, uint32_t width, uint32_t ms)
{
    return transfer(q, item, width, ms, false);
}
int liot_rtos_queue_release(liot_queue_t q, uint32_t width, uint8_t *item, uint32_t ms)
{
    return transfer(q, item, width, ms, true);
}
int liot_rtos_queue_get_cnt(liot_queue_t q, uint32_t *count)
{
    pthread_mutex_lock(&q->lock);
    *count = q->count;
    return pthread_mutex_unlock(&q->lock);
}
int liot_rtos_queue_reset(liot_queue_t q)
{
    pthread_mutex_lock(&q->lock);
    q->count = 0;
    pthread_cond_broadcast(&q->changed);
    return pthread_mutex_unlock(&q->lock);
}
int liot_rtos_queue_delete(liot_queue_t q)
{
    assert(!pthread_cond_destroy(&q->changed));
    assert(!pthread_mutex_destroy(&q->lock));
    free(q);
    return 0;
}
int liot_rtos_semaphore_create_ex(liot_sem_t *sem, uint32_t initial, uint32_t max)
{
    assert(!initial && max == 1);
    return liot_rtos_queue_create(sem, 1, 1);
}
int liot_rtos_semaphore_wait(liot_sem_t sem, uint32_t ms)
{
    uint8_t item;
    return transfer(sem, &item, 1, ms, false);
}
int liot_rtos_semaphore_release(liot_sem_t sem)
{
    uint8_t item = 1;
    return transfer(sem, &item, 1, 0, true);
}
int liot_rtos_semaphore_delete(liot_sem_t sem) { return liot_rtos_queue_delete(sem); }
