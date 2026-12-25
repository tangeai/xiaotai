// SPDX-License-Identifier: MIT
/* Deterministic two-task scheduler. Inject another task or ISR exactly at
 * pend, including the window after registration but before sleeping. */
#include "mock_sync.h"
#include "xiaotai/port/os.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

volatile unsigned char OSRunning;
volatile uint32_t mock_jiffies = 10, mock_period = 9999;
static int a, b;
void *OSTCBCur[2] = {NULL, &a};
static unsigned spin_depth, objects, waits, first_ticks, allocations;
static bool isr, kernel, fail_alloc, fail_pend, expire_during_post;
static void (*on_owned)(void);
static int fail_create;
static void (*on_wait)(void);

void spin_lock_init(unsigned *lock) { *lock = 0; }
void spin_lock(unsigned *lock) { assert(!*lock); *lock = 1; ++spin_depth; }
void spin_unlock(unsigned *lock) { assert(*lock && spin_depth); *lock = 0; --spin_depth; }
void uCOS_ENTER_CRITICAL(void) { assert(!kernel); kernel = true; }
void uCOS_EXIT_CRITICAL(void) { assert(kernel); kernel = false; }
int is_cpu_int_nesting(void) { return isr; }
uint32_t mock_count(void) { return 0; }
void OS_SchedRoundRobin(void *task) { (void)task; abort(); }
int OS_Sched(void) { abort(); }
void os_time_dly(int ticks) { (void)ticks; abort(); }
uint16_t usr_timer_add(void *p, void (*cb)(void *), uint32_t ms, uint8_t prio)
{
    (void)p; (void)cb; (void)ms; (void)prio;
    abort();
}

static void suspend_task(uint16_t ticks)
{
    assert(!isr && !spin_depth && !kernel);
    if (!waits++) first_ticks = ticks;
    assert(waits < 100);
    if (on_wait) {
        void (*action)(void) = on_wait;
        on_wait = NULL;
        void *saved = OSTCBCur[1];
        OSTCBCur[1] = &b;
        action();
        OSTCBCur[1] = saved;
    } else {
        assert(ticks); /* A poll or expired deadline must never pend forever. */
        mock_jiffies += ticks;
    }
}

int OSSemCreate(OS_EVENT *s, uint16_t count)
{
    assert(!spin_depth);
    if (fail_create && !--fail_create) return 5;
    *s = (OS_EVENT){.live = true, .count = count};
    ++objects;
    return OS_NO_ERR;
}

int OSSemDel(OS_EVENT *s, int opt)
{
    assert(s->live && !spin_depth && opt == OS_DEL_NO_PEND);
    --objects;
    s->live = false;
    return OS_NO_ERR;
}

int OSSemPost(OS_EVENT *s)
{
    assert(!spin_depth && !kernel && s->live);
    ++s->count;
    return OS_NO_ERR;
}

int OSSemPend(OS_EVENT *s, uint16_t ticks)
{
    assert(s->live && !isr && !spin_depth);
    if (fail_pend) return 2;
    if (!s->count) suspend_task(ticks);
    if (expire_during_post) {
        expire_during_post = false;
        return OS_TIMEOUT;
    }
    if (!s->count) return OS_TIMEOUT;
    --s->count;
    return OS_NO_ERR;
}

int OSMutexCreate(OS_EVENT *m)
{
    /* The pinned create and accept paths leave the nesting word untouched. */
    assert(!m->count);
    return OSSemCreate(m, 0);
}

int OSMutexAccept(OS_EVENT *m)
{
    assert(!isr && !kernel && m->live);
    if (m->OSEventPtr) return 0;
    m->OSEventPtr = OSTCBCur[1];
    return 1;
}

int OSMutexPend(OS_EVENT *m, uint16_t ticks)
{
    assert(!isr && !spin_depth && !kernel && m->live);
    if (m->OSEventPtr && m->OSEventPtr != OSTCBCur[1]) suspend_task(ticks);
    if (m->OSEventPtr && m->OSEventPtr != OSTCBCur[1]) return OS_TIMEOUT;
    m->OSEventPtr = OSTCBCur[1];
    ++m->count;
    if (on_owned) {
        void (*action)(void) = on_owned;
        on_owned = NULL;
        void *saved = OSTCBCur[1];
        OSTCBCur[1] = &b;
        action();
        OSTCBCur[1] = saved;
    }
    return OS_NO_ERR;
}

int OSMutexPost(OS_EVENT *m)
{
    assert(m->live && m->OSEventPtr == OSTCBCur[1] && m->count == 1);
    if (!--m->count) m->OSEventPtr = NULL;
    return OS_NO_ERR;
}

int OSMutexDel(OS_EVENT *m, int opt)
{
    assert(!m->OSEventPtr);
    return OSSemDel(m, opt);
}

void *xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    assert(kind == XIAOTAI_MEM_BULK && !spin_depth && size);
    if (fail_alloc) return NULL;
    ++allocations;
    return malloc(size);
}

void xiaotai_mem_free(void *ptr)
{
    if (ptr) --allocations;
    free(ptr);
}

static xiaotai_mutex_t mutex;
static xiaotai_signal_t signal;
static xiaotai_queue_t queue;
static xiaotai_events_t events;

static void release_mutex(void) { xiaotai_mutex_unlock(&mutex); }

static void give_irq(void)
{
    isr = true;
    assert(xiaotai_in_isr());
    xiaotai_signal_give_from_isr(&signal);
    isr = false;
}

static void take_before_wake(void)
{
    give_irq();
    assert(xiaotai_signal_take(&signal, 0));
    ++mock_jiffies;
}

static void check_sync(void)
{
    xiaotai_critical_t lock;
    xiaotai_critical_init(&lock);
    xiaotai_critical_enter(&lock);
    assert(spin_depth == 1 && !xiaotai_in_isr());
    (void)xiaotai_time_us();
    assert(spin_depth == 1);
    xiaotai_critical_exit(&lock);
    memset(&mutex, 0xa5, sizeof(mutex));
    assert(xiaotai_mutex_init(NULL) == XIAOTAI_ERR_INVALID_ARG);
    fail_create = 1;
    assert(xiaotai_mutex_init(&mutex) != XIAOTAI_OK);
    assert(xiaotai_mutex_init(&mutex) == XIAOTAI_OK);
    OSRunning = 1;
    assert(!xiaotai_mutex_lock(&mutex, 0));
    OSRunning = 0;
    isr = true;
    assert(!xiaotai_mutex_lock(&mutex, 0));
    isr = false;
    assert(xiaotai_mutex_lock(&mutex, 0));
    assert(!xiaotai_mutex_lock(&mutex, 0));
    OSTCBCur[1] = &b;
    release_mutex(); /* Foreign release must not decrement nesting. */
    assert(!xiaotai_mutex_lock(&mutex, 0) && !waits);
    assert(!xiaotai_mutex_lock(&mutex, 11) && waits == 1 && first_ticks == 2);
    OSTCBCur[1] = &a;
    release_mutex();
    OSTCBCur[1] = &b;
    assert(xiaotai_mutex_lock(&mutex, 0));
    OSTCBCur[1] = &a;
    on_wait = release_mutex;
    waits = 0;
    assert(xiaotai_mutex_lock(&mutex, XIAOTAI_WAIT_FOREVER));
    assert(waits == 1 && first_ticks == 0);
    release_mutex();
    xiaotai_mutex_deinit(&mutex);

    assert(xiaotai_signal_init(&signal) == XIAOTAI_OK);
    waits = 0;
    assert(!xiaotai_signal_take(&signal, 0));
    xiaotai_signal_give(&signal);
    give_irq();
    assert(xiaotai_signal_take(&signal, 0));
    assert(!xiaotai_signal_take(&signal, 0) && !waits);
    on_wait = give_irq;
    assert(xiaotai_signal_take(&signal, XIAOTAI_WAIT_FOREVER));
    assert(waits == 1 && !first_ticks);
    waits = 0;
    assert(!xiaotai_signal_take(&signal, 655351));
    assert(waits == 2 && first_ticks == UINT16_MAX);
    waits = 0;
    on_wait = take_before_wake;
    assert(!xiaotai_signal_take(&signal, 20));
    assert(waits == 2 && first_ticks == 2);
    fail_pend = true;
    assert(!xiaotai_signal_take(&signal, XIAOTAI_WAIT_FOREVER));
    fail_pend = false;
    xiaotai_signal_deinit(&signal);
}

static void put_item(void)
{
    int n = 71;
    assert(xiaotai_queue_send(&queue, &n, 0));
}

static void reset_queue(void) { xiaotai_queue_reset(&queue); }

static void poll_busy_queue(void)
{
    int n = 0;
    assert(!xiaotai_queue_send(&queue, &n, 0));
    assert(!xiaotai_queue_receive(&queue, &n, 0));
}

static void check_queue(void)
{
    int n = 19, out = 0;
    assert(xiaotai_queue_init(&queue, SIZE_MAX, 2, XIAOTAI_MEM_BULK) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_queue_init(&queue, 0, 1, XIAOTAI_MEM_BULK) == XIAOTAI_ERR_INVALID_ARG);
    fail_alloc = true;
    assert(xiaotai_queue_init(&queue, 2, sizeof(n), XIAOTAI_MEM_BULK) == XIAOTAI_ERR_NO_MEM);
    fail_alloc = false;
    for (int i = 1; i <= 3; ++i) {
        fail_create = i;
        assert(xiaotai_queue_init(&queue, 2, sizeof(n), XIAOTAI_MEM_BULK) != XIAOTAI_OK);
        assert(!allocations && !objects);
    }
    assert(xiaotai_queue_init(&queue, 2, sizeof(n), XIAOTAI_MEM_BULK) == XIAOTAI_OK);
    waits = 0;
    assert(xiaotai_queue_send(&queue, &n, 0));
    n = 23;
    on_owned = poll_busy_queue;
    put_item();
    assert(!on_owned);
    assert(xiaotai_queue_count(&queue) == 2 && !xiaotai_queue_send(&queue, &n, 0));
    assert(xiaotai_queue_receive(&queue, &out, 0) && out == 19);
    assert(xiaotai_queue_send(&queue, &n, 0));
    assert(xiaotai_queue_receive(&queue, &out, 0) && out == 71);
    assert(xiaotai_queue_receive(&queue, &out, 0) && out == 23);
    assert(!xiaotai_queue_receive(&queue, &out, 0) && !waits);
    on_wait = put_item;
    assert(xiaotai_queue_receive(&queue, &out, 10) && out == 71);
    put_item();
    put_item();
    on_wait = reset_queue;
    assert(xiaotai_queue_send(&queue, &n, 20));
    assert(xiaotai_queue_count(&queue) == 1);
    xiaotai_queue_deinit(&queue);
    assert(xiaotai_queue_init(&queue, 1, sizeof(n), XIAOTAI_MEM_BULK) == XIAOTAI_OK);
    put_item();
    xiaotai_queue_overwrite(&queue, &n);
    assert(xiaotai_queue_receive(&queue, &out, 0) && out == 23);
    assert(!xiaotai_queue_receive(&queue, &out, 1));
    xiaotai_queue_deinit(&queue);
}

static void set_bits(void) { xiaotai_events_set(&events, 6); }

static void wait_also(void)
{
    on_wait = set_bits;
    assert(xiaotai_events_wait(&events, 2, false, true, 10) == 0x800006);
}

static void at_deadline(void)
{
    ++mock_jiffies;
    set_bits();
    expire_during_post = true;
}

static void check_events(void)
{
    assert(xiaotai_events_init(&events) == XIAOTAI_OK);
    xiaotai_events_set(&events, 0xff800001u);
    assert(xiaotai_events_get(&events) == 0x800001);
    assert(xiaotai_events_wait(&events, 3, true, true, 0) == 0x800001);
    assert(xiaotai_events_wait(&events, 3, true, true, 1) == 0x800001);
    assert(xiaotai_events_wait(&events, 3, false, true, 0) == 0x800001);
    assert(xiaotai_events_get(&events) == 0x800000);
    on_wait = wait_also;
    assert(xiaotai_events_wait(&events, 6, true, true, 11) == 0x800006);
    assert(xiaotai_events_get(&events) == 0x800000);
    on_wait = at_deadline;
    assert(xiaotai_events_wait(&events, 6, true, true, 10) == 0x800006);
    assert(!expire_during_post);
    assert(xiaotai_events_get(&events) == 0x800000);
    xiaotai_events_clear(&events, 0x800000);
    assert(!xiaotai_events_get(&events));
    xiaotai_events_deinit(&events);
}

int main(void)
{
    check_sync();
    check_queue();
    check_events();
    assert(!objects && !allocations && !spin_depth && !kernel && !on_wait);
    puts("BR28 synchronization, queue transfers and event snapshots passed");
}
