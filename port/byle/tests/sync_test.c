// SPDX-License-Identifier: MIT
/* Deterministic two-task scheduler. Inject another task or ISR exactly at
 * pend, including the window after registration but before sleeping. */
#include "mock_sync.h"
#include "clock_internal.h"
#include "timezone_internal.h"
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
static OS_EVENT *guard;
static unsigned queue_posts;
static int fail_create;
static bool fail_owner_pend;
static void (*on_wait)(void);
static void (*after_unlock)(void);

void spin_lock_init(unsigned *lock) { *lock = 0; }
void spin_lock(unsigned *lock) { assert(!*lock); *lock = 1; ++spin_depth; }
void spin_unlock(unsigned *lock)
{
    assert(*lock && spin_depth);
    *lock = 0;
    if (!--spin_depth && after_unlock) {
        void (*action)(void) = after_unlock;
        after_unlock = NULL;
        void *saved = OSTCBCur[1];
        OSTCBCur[1] = &b;
        action();
        OSTCBCur[1] = saved;
    }
}
void uCOS_ENTER_CRITICAL(void) { assert(!kernel); kernel = true; }
void uCOS_EXIT_CRITICAL(void) { assert(kernel); kernel = false; }
int is_cpu_int_nesting(void) { return isr; }
static uint32_t timer_count;
uint32_t mock_count(void) { return timer_count; }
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
    assert(!spin_depth && !s->count);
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
    if (guard) {
        assert(!guard->OSEventPtr); /* A higher-priority task may run here. */
        ++queue_posts;
    }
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
    int rc = OSSemCreate(m, 0);
    if (rc == OS_NO_ERR && allocations) guard = m;
    return rc;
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
    if (fail_owner_pend && m->OSEventPtr == OSTCBCur[1]) return 2;
    if (m->OSEventPtr && m->OSEventPtr != OSTCBCur[1]) suspend_task(ticks);
    if (m->OSEventPtr && m->OSEventPtr != OSTCBCur[1]) return OS_TIMEOUT;
    m->OSEventPtr = OSTCBCur[1];
    ++m->count;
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
    if (m == guard) guard = NULL;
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
static xiaotai_signal_t s_signal;
static xiaotai_queue_t queue;
static xiaotai_events_t events;

static void release_mutex(void) { xiaotai_mutex_unlock(&mutex); }

static void give_irq(void)
{
    isr = true;
    assert(xiaotai_in_isr());
    xiaotai_signal_give_from_isr(&s_signal);
    isr = false;
}

static void take_before_wake(void)
{
    give_irq();
    assert(xiaotai_signal_take(&s_signal, 0));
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
    release_mutex();
    OSRunning = 0;
    OSTCBCur[1] = NULL;
    release_mutex();
    assert(!xiaotai_mutex_lock(&mutex, 0));
    OSTCBCur[1] = &a;
    isr = true;
    assert(!xiaotai_mutex_lock(&mutex, 0));
    isr = false;
    fail_owner_pend = true;
    assert(!xiaotai_mutex_lock(&mutex, 0));
    fail_owner_pend = false;
    OSTCBCur[1] = &b;
    assert(xiaotai_mutex_lock(&mutex, 0)); /* Recovery must not strand A's lock. */
    OSRunning = 1;
    release_mutex();
    OSRunning = 0;
    assert(!xiaotai_mutex_lock(&mutex, 0));
    release_mutex();
    OSTCBCur[1] = &a;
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

    assert(xiaotai_signal_init(NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_signal_give(NULL);
    xiaotai_signal_give_from_isr(NULL);
    assert(!xiaotai_signal_take(NULL, 0));
    xiaotai_signal_deinit(NULL);
    memset(&s_signal, 0xa5, sizeof(s_signal));
    assert(xiaotai_signal_init(&s_signal) == XIAOTAI_OK);
    waits = 0;
    assert(!xiaotai_signal_take(&s_signal, 0));
    xiaotai_signal_give(&s_signal);
    give_irq();
    assert(xiaotai_signal_take(&s_signal, 0));
    assert(!xiaotai_signal_take(&s_signal, 0) && !waits);
    on_wait = give_irq;
    assert(xiaotai_signal_take(&s_signal, XIAOTAI_WAIT_FOREVER));
    assert(waits == 1 && !first_ticks);
    waits = 0;
    assert(!xiaotai_signal_take(&s_signal, 655351));
    assert(waits == 2 && first_ticks == UINT16_MAX);
    waits = 0;
    on_wait = take_before_wake;
    assert(!xiaotai_signal_take(&s_signal, 20));
    assert(waits == 2 && first_ticks == 2);
    fail_pend = true;
    assert(!xiaotai_signal_take(&s_signal, XIAOTAI_WAIT_FOREVER));
    fail_pend = false;
    xiaotai_signal_deinit(&s_signal);
}

static void put_item(void)
{
    int n = 71;
    assert(xiaotai_queue_send(&queue, &n, 0));
}

static void reset_queue(void) { xiaotai_queue_reset(&queue); }

/* Task B is in a short queue operation (e.g. count). Finish it when
 * task A reaches the mutex. Neither operation waits for a slot or item. */
static void finish_count(void)
{
    assert(OSMutexPost(guard) == OS_NO_ERR);
}

static void hold_queue(void (*finish)(void))
{
    assert(guard && !on_wait);
    OSTCBCur[1] = &b;
    assert(OSMutexPend(guard, 0) == OS_NO_ERR);
    OSTCBCur[1] = &a;
    on_wait = finish;
    waits = 0;
}

static void finish_and_fill(void)
{
    finish_count();
    put_item();
}

static void finish_and_empty(void)
{
    finish_count();
    reset_queue();
}

static void check_contended_poll(void)
{
    int n = 42, out = 0;
    hold_queue(finish_count);
    assert(xiaotai_queue_send(&queue, &n, 0));
    assert(!on_wait && waits == 1 && !first_ticks);
    hold_queue(finish_count);
    assert(xiaotai_queue_receive(&queue, &out, 0) && out == n);
    assert(!on_wait && waits == 1 && !first_ticks);

    /* Recheck the actual queue after the competing operation completes. */
    put_item();
    hold_queue(finish_and_fill);
    assert(!xiaotai_queue_send(&queue, &n, 0));
    assert(!on_wait && waits == 1 && xiaotai_queue_count(&queue) == 2);
    hold_queue(finish_and_empty);
    assert(!xiaotai_queue_receive(&queue, &out, 0));
    assert(!on_wait && waits == 1 && xiaotai_queue_count(&queue) == 0);

    /* Only zero-time polls may wait unconditionally for the internal
     * mutex. A finite transfer still spends its original time budget. */
    hold_queue(NULL);
    assert(!xiaotai_queue_send(&queue, &n, 11));
    assert(waits == 1 && first_ticks == 2);
    OSTCBCur[1] = &b;
    finish_count();
    OSTCBCur[1] = &a;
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
    check_contended_poll();
    waits = 0;
    assert(xiaotai_queue_send(&queue, &n, 0));
    n = 23;
    put_item();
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
    assert(xiaotai_queue_count(&queue) == 1 && queue_posts == 2);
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
    assert(xiaotai_events_init(NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_events_set(NULL, 1);
    xiaotai_events_clear(NULL, 1);
    assert(!xiaotai_events_get(NULL));
    assert(!xiaotai_events_wait(NULL, 1, false, false, 0));
    xiaotai_events_deinit(NULL);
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

/* Link the real clock gate against the BR28 clock, mutex and events.
 * A trusted external update must never start a network service. */
void clock_service_poll(void) { assert(!spin_depth && !isr); }
uint32_t clock_service_budget(size_t servers) { (void)servers; abort(); }
bool clock_service_start(const clock_servers_t *servers, bool release)
{
    (void)servers; (void)release; abort();
}
void clock_service_wait_timed_out(void) { abort(); }
bool clock_parallel_probe(const clock_servers_t *servers, int64_t *ms, uint32_t *invalid)
{
    (void)servers; (void)ms; (void)invalid; abort();
}

static void correct_clock(void)
{
    assert(xiaotai_clock_set_unix_ms(XIAOTAI_CLOCK_VALID_AFTER_S * 1000 + 1) == XIAOTAI_OK);
}

static void check_offset(int64_t utc_s, int32_t offset)
{
    xiaotai_clock_fields_t local;
    assert(xiaotai_clock_local(utc_s * 1000, &local) == XIAOTAI_OK);
    assert(local.utc_offset_s == offset);
}

static void check_zone_transitions(void)
{
    const int64_t jan1 = 1767225600; /* 2026-01-01 00:00 UTC after a non-leap year */
    const int64_t july1 = 1782864000;
    assert(xiaotai_clock_local(jan1 * 1000, NULL) == XIAOTAI_ERR_INVALID_ARG);
    check_offset(jan1, 28800); /* CST-8 from init */

    /* Day 365 of 2025 and day 0 of 2026 overlap. Both rules switch
     * at midnight UTC after accounting for the pre-transition offset. */
    assert(xiaotai_clock_set_timezone("AAA0BBB-1,0/0,365/1") == XIAOTAI_OK);
    check_offset(jan1 - 1, 3600);
    check_offset(jan1, 3600);
    check_offset(jan1 + 1, 3600);
    check_offset(july1, 3600);
    check_offset(1735603200, 0); /* day 365 of leap year 2024 is Dec 31 */
    check_offset(1735689600, 3600);
    assert(xiaotai_clock_set_timezone("AAA-1BBB0,0/1,365/0") == XIAOTAI_OK);
    check_offset(jan1 - 1, 0);
    check_offset(jan1, 0);
    check_offset(jan1 + 1, 0);
    check_offset(july1, 0);
    /* With a -1 h DST offset, local midnight is 01:00 UTC. */
    assert(xiaotai_clock_set_timezone("AAA0BBB1,0/1,365/0") == XIAOTAI_OK);
    check_offset(jan1 + 3599, -3600);
    check_offset(jan1 + 3600, -3600);
    check_offset(jan1 + 3601, -3600);
    assert(xiaotai_clock_set_timezone("AAA0BBB1,M3.5.0/2,M10.5.0/2") == XIAOTAI_OK);
    check_offset(jan1, 0);
    check_offset(july1, -3600);

    /* Equal instants within a single rule year leave no DST interval. */
    assert(xiaotai_clock_set_timezone("AAA0BBB-1,100/0,100/1") == XIAOTAI_OK);
    check_offset(july1, 0);
    assert(xiaotai_clock_set_timezone("CST-8") == XIAOTAI_OK);
    assert(xiaotai_clock_set_timezone("AAA1BBB,M4.2.0,broken") == XIAOTAI_FAIL);
    check_offset(jan1, 28800);
    byle_zone_apply(); /* Single task: reapply the last successfully staged rule. */
    check_offset(jan1, 28800);
}

static void check_timezone(void)
{
    xiaotai_clock_fields_t local;
    char rule[XIAOTAI_CLOCK_NAME_MAX];
    const int64_t last = INT64_C(2147483647) * 1000;
    assert(xiaotai_clock_local(INT64_C(1735660800999), &local) == XIAOTAI_OK);
    assert(local.year == 2025 && local.month == 1 && local.day == 1 && local.weekday == 3);
    assert(!local.hour && !local.minute && !local.second && local.utc_offset_s == 28800);
    assert(getenv("TZ") && !strcmp(getenv("TZ"), "UTC0"));
    assert(xiaotai_clock_local(last, &local) == XIAOTAI_ERR_INVALID_ARG);

    check_zone_transitions();
    char east[] = "EST5EDT,M3.2.0/2,M11.1.0/2";
    assert(xiaotai_clock_set_timezone(east) == XIAOTAI_OK);
    east[0] = 'X';
    check_offset(1741503599, -18000); /* 2025-03-09 06:59:59 UTC */
    check_offset(1741503600, -14400);
    check_offset(1762063199, -14400); /* 2025-11-02 05:59:59 UTC */
    check_offset(1762063200, -18000);
    assert(xiaotai_clock_local(0, &local) == XIAOTAI_ERR_INVALID_ARG);

    const char *bad[] = {"Asia/Shanghai", "AB0", "UTC25", "UTC0:60", "EST5EDT",
                         "AAA0BBB,J0,J100", "AAA0BBB,M13.1.0,320", "AAA0BBB,1,2/1:xx",
                         "AAA0BBB,1,2junk", "UTC99999999999999999999"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        assert(xiaotai_clock_set_timezone(bad[i]) == XIAOTAI_FAIL);
        assert(xiaotai_clock_timezone(rule, sizeof(rule)) == XIAOTAI_OK);
        assert(!strcmp(rule, "EST5EDT,M3.2.0/2,M11.1.0/2"));
        check_offset(1741503600, -14400);
    }
    assert(xiaotai_clock_set_timezone("AEST-10AEDT-11,M10.1.0,M4.1.0/3") == XIAOTAI_OK);
    check_offset(1735689600, 39600);
    check_offset(1751328000, 36000);
    assert(xiaotai_clock_set_timezone("AAA0BBB,J60/0,300") == XIAOTAI_OK);
    check_offset(1709164800, 0); /* Feb 29 is skipped by J60 */
    check_offset(1709251200, 3600);
    assert(xiaotai_clock_set_timezone("AAA-8BBB-9,J1/0,150") == XIAOTAI_OK);
    check_offset(1735660799, 28800); /* 2025 local rule starts in 2024 UTC */
    check_offset(1735660800, 32400);
    assert(xiaotai_clock_set_timezone("CET-1CEST,M3.5.0,M10.5.0/3") == XIAOTAI_OK);
    check_offset(1761440399, 7200); /* October 2025 has only four Sundays */
    check_offset(1761440400, 3600);
    assert(xiaotai_clock_set_timezone("<+0545>-5:45") == XIAOTAI_OK);
    check_offset(0, 20700);
    assert(xiaotai_clock_set_timezone("") == XIAOTAI_OK);
    check_offset(0, 0);
    assert(xiaotai_clock_set_timezone(NULL) == XIAOTAI_OK);
    assert(xiaotai_clock_timezone(rule, sizeof(rule)) == XIAOTAI_OK && !rule[0]);
    assert(xiaotai_clock_local(last + 999, &local) == XIAOTAI_OK);
    assert(xiaotai_clock_local(last + 1000, &local) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_clock_synced() && !strcmp(getenv("TZ"), "UTC0"));
}

static void check_wall_clock(void)
{
    const char *servers[] = {"time.invalid"};
    const xiaotai_clock_config_t cfg = {
        .servers = servers, .server_count = 1, .trust_kept_time = true, .timezone = "CST-8",
    };
    const int64_t cutoff = XIAOTAI_CLOCK_VALID_AFTER_S * 1000;
    const int64_t epoch = cutoff + 12345;
    assert(xiaotai_clock_unix_ms() == 0);
    assert(xiaotai_clock_set_unix_ms(epoch) == XIAOTAI_ERR_INVALID_STATE);
    assert(setenv("TZ", "UTC0", 1) == 0);
    xiaotai_clock_config_t invalid = cfg;
    invalid.timezone = "EST5EDT";
    assert(xiaotai_clock_init(&invalid) == XIAOTAI_FAIL);
    assert(xiaotai_clock_init(&cfg) == XIAOTAI_OK);
    check_timezone();
    assert(!xiaotai_clock_synced());
    assert(xiaotai_clock_set_unix_ms(cutoff) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_clock_synced() && xiaotai_clock_unix_ms() == 0);

    /* Start 501 us before a tick. Crossing a millisecond boundary on the
     * uptime clock is not a full elapsed millisecond since the update. */
    timer_count = 9499;
    const int64_t start = xiaotai_time_us();
    assert(xiaotai_clock_set_unix_ms(epoch) == XIAOTAI_OK);
    assert(xiaotai_clock_synced() && xiaotai_clock_sync(0) == XIAOTAI_OK);
    assert(xiaotai_clock_unix_ms() == epoch);
    ++mock_jiffies;
    timer_count = 498;
    assert(xiaotai_clock_unix_ms() == epoch);
    timer_count = 499;
    assert(xiaotai_clock_unix_ms() == epoch + 1);

    /* Task B corrects the clock backwards just after A's snapshot. A must
     * still return the old sample. The next read sees the new anchor. */
    after_unlock = correct_clock;
    assert(xiaotai_clock_unix_ms() == epoch + 1);
    assert(!after_unlock);
    assert(xiaotai_clock_unix_ms() == cutoff + 1 && xiaotai_time_us() == start + 1000);
    xiaotai_clock_stats_t stats;
    xiaotai_clock_stats(&stats);
    assert(stats.syncs == 2 && stats.last_step_ms == -12345 && !stats.starts);
    assert(stats.last_sync_uptime_us == start + 1000);
    assert(!clock_wall_set(cutoff) && xiaotai_clock_unix_ms() == cutoff + 1);
    assert(!clock_wall_set(INT64_MIN) && xiaotai_clock_unix_ms() == cutoff + 1);

    /* Sample within the half-range used by the tick extender. */
    for (int i = 1; i <= 3; ++i) {
        mock_jiffies += UINT32_C(0x60000000);
        assert(xiaotai_clock_unix_ms() == cutoff + 1 + i * INT64_C(0x60000000) * 10);
    }
    assert(xiaotai_clock_set_unix_ms(INT64_MAX - 1) == XIAOTAI_OK);
    ++mock_jiffies;
    assert(xiaotai_clock_unix_ms() == INT64_MAX);
    assert(xiaotai_clock_set_unix_ms(epoch) == XIAOTAI_OK);
    assert(xiaotai_clock_unix_ms() == epoch);
    xiaotai_clock_stats(&stats);
    assert(stats.last_step_ms == INT32_MIN);
    clock_fixture_reset();
}

int main(void)
{
    check_sync();
    check_queue();
    check_events();
    check_wall_clock();
    assert(!objects && !allocations && !spin_depth && !kernel && !on_wait);
    puts("BR28 synchronization, queue transfers, event snapshots and wall clock passed");
}
