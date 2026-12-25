// SPDX-License-Identifier: MIT
#include "xiaotai/port/os.h"
#include "time_internal.h"
#include "mock_time.h"

#include <assert.h>
#include <stdio.h>

volatile uint32_t mock_jiffies = 10; /* BR28 system.a startup value. */
volatile uint32_t mock_period = 9999;
static uint32_t count;
static bool reload_period, wake_early;
static bool advance_during_read, locked, scheduling, timer_available;
static unsigned rotations, schedules, delays, first_delay;
static uint64_t slept;
static int current;
void *OSTCBCur[2] = {NULL, &current};
static void (*sample)(void *);

void spin_lock(unsigned *lock)
{
    assert(!locked && !*lock);
    locked = true;
    *lock = 1;
}

void spin_unlock(unsigned *lock)
{
    assert(locked && *lock);
    *lock = 0;
    locked = false;
}

uint32_t mock_count(void)
{
    assert(locked);
    uint32_t result = count;
    if (reload_period) {
        reload_period = false;
        mock_period = 19999;
        count = 6000;
    }
    if (advance_during_read) {
        ++mock_jiffies;
        count = 3;
        advance_during_read = false;
    }
    return result;
}

void uCOS_ENTER_CRITICAL(void) { assert(!scheduling); scheduling = true; }
void uCOS_EXIT_CRITICAL(void) { assert(scheduling); scheduling = false; }
void OS_SchedRoundRobin(void *task)
{
    assert(scheduling && task == &current);
    ++rotations;
}

int OS_Sched(void)
{
    assert(!locked && !scheduling && rotations > schedules);
    ++schedules;
    return 0;
}

void os_time_dly(int ticks)
{
    assert(!locked && !scheduling && ticks > 0 && ticks <= UINT16_MAX);
    if (!delays++) first_delay = (unsigned)ticks;
    assert(delays < 10000);
    if (wake_early) {
        wake_early = false;
        ticks = 1;
    }
    slept += (unsigned)ticks;
    mock_jiffies += (unsigned)ticks;
    count = 0; /* Wake on a tick boundary, regardless of the starting phase. */
}

uint16_t usr_timer_add(void *priv, void (*callback)(void *), uint32_t ms, uint8_t priority)
{
    assert(!priv && callback && ms == 3600000U && priority == 0 && !locked);
    if (!timer_available) return 0;
    assert(!sample);
    sample = callback;
    return 1;
}

static void check_time(void)
{
    assert(!byle_time_init());
    timer_available = true;
    assert(byle_time_init() && sample);
    assert(byle_time_init());
    assert(xiaotai_time_us() == 0);
    mock_jiffies = 9;
    assert(xiaotai_time_us() == 0);
    mock_jiffies = 10;
    count = 10000;
    assert(xiaotai_time_us() == 0); /* Count above period during reload. */
    count = 4000;
    reload_period = true;
    assert(xiaotai_time_us() == 3000);
    count = 0;
    assert(xiaotai_time_us() == 3000); /* Counter wrapped ahead of tick ISR. */
    mock_period = UINT32_MAX;
    count = UINT32_C(1) << 31;
    assert(xiaotai_time_us() == 5000);
    mock_period = 239999;
    count = 120000;
    assert(xiaotai_time_us() == 5000);
    mock_period = 0;
    count = 0;
    assert(xiaotai_time_us() == 5000); /* Timer is being reprogrammed. */
    mock_period = 9999;
    count = 9998;
    advance_during_read = true;
    assert(xiaotai_time_us() == 10003);

    /* The SDK's millisecond helper masks off high bits of the raw tick. */
    mock_jiffies = 0x07ffffff;
    int64_t before = xiaotai_time_us();
    ++mock_jiffies;
    assert(xiaotai_time_us() == before + 10000);
    /* Cross the 32-bit millisecond boundary independently of tick wrap. */
    mock_jiffies = 10 + UINT32_MAX / 10;
    before = xiaotai_time_us();
    ++mock_jiffies;
    assert(xiaotai_time_us() == before + 10000);
    assert(xiaotai_time_us() > (int64_t)UINT32_MAX * 1000);
    --mock_jiffies;
    assert(xiaotai_time_us() == before + 10000); /* Stale read. */
    mock_jiffies = 0x7fffffff;
    sample(NULL);
    mock_jiffies = 0xbfffffff;
    sample(NULL);
    mock_jiffies = UINT32_MAX - 1;
    before = xiaotai_time_us();
    mock_jiffies = 2;
    assert(xiaotai_time_us() == before + 40000);
    mock_jiffies = 12;
    assert(xiaotai_time_us() == before + 140000);

    /* No application reads for 500 days. Only the registered callback
     * extends the clock across a full cycle of the 100 Hz counter. */
    before = xiaotai_time_us();
    for (unsigned hour = 0; hour < 12000; ++hour) {
        mock_jiffies += 3600U * OS_TICKS_PER_SEC;
        sample(NULL);
    }
    assert(xiaotai_time_us() == before + 12000 * INT64_C(3600000000));
    assert(!locked);
}

static void check_wait(void)
{
    assert(byle_wait_next(byle_wait_deadline(0)).kind == BYLE_POLL);
    assert(byle_wait_next(byle_wait_deadline(XIAOTAI_WAIT_FOREVER)).kind == BYLE_FOREVER);
    int64_t deadline = byle_wait_deadline(11);
    byle_wait_t wait = byle_wait_next(deadline);
    assert(wait.kind == BYLE_TIMED && wait.ticks == 2);
    ++mock_jiffies;
    assert(byle_wait_next(deadline).ticks == 1);
    count += 1000;
    assert(byle_wait_next(deadline).kind == BYLE_EXPIRED);
    deadline = byle_wait_deadline(UINT32_MAX - 1);
    wait = byle_wait_next(deadline);
    assert(wait.kind == BYLE_TIMED && wait.ticks == UINT16_MAX);
    mock_jiffies += wait.ticks;
    assert(byle_wait_next(deadline).kind == BYLE_TIMED);
}

static void check_delay(uint32_t ms, uint32_t phase, unsigned first, uint64_t total)
{
    count = phase;
    delays = first_delay = 0;
    slept = 0;
    int64_t start = xiaotai_time_us();
    xiaotai_delay_ms(ms);
    assert(first_delay == first && slept == total);
    assert(xiaotai_time_us() - start >= (int64_t)ms * 1000);
}

int main(void)
{
    check_time();
    check_wait();
    xiaotai_delay_ms(0);
    assert(schedules == 1 && rotations == 1 && delays == 0);
    check_delay(1, 0, 1, 1);
    check_delay(10, 0, 1, 1);
    check_delay(11, 0, 2, 2);
    wake_early = true;
    check_delay(30, 0, 3, 3);
    assert(delays == 2);
    check_delay(19, 9500, 2, 3);
    check_delay(655351, 0, UINT16_MAX, 65536);
    check_delay(UINT32_MAX, 0, UINT16_MAX, 429496730);
    assert(schedules == 1 && rotations == 1);
    puts("BR28 monotonic time, delays and wait deadlines passed");
    return 0;
}
