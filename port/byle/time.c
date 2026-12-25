// SPDX-License-Identifier: MIT
/* Include the BR28 typedef for bool before the standard C bool macro. */
#ifdef XIAOTAI_BYLE_TIME_SDK_HEADER
#include XIAOTAI_BYLE_TIME_SDK_HEADER
#else
#include "os/os_api.h"
#include "system/spinlock.h"
#include "system/timer.h"
#endif

#include "xiaotai/port/os.h"
#include "time_internal.h"
#include "clock_internal.h"

_Static_assert(OS_TICKS_PER_SEC > 0 && 1000000 % OS_TICKS_PER_SEC == 0, "whole microseconds per tick");
/* Pinned BR28 system.a (init.c.o) starts jiffies at 10, not zero. */
enum { BOOT_TICKS = 10, TICK_US = 1000000 / OS_TICKS_PER_SEC };

static DEFINE_SPINLOCK(s_time_lock);

static int64_t uptime_locked(void)
{
    /* Core 0 advances the 32-bit jiffies clock. The SDK's jiffies_msec()
     * masks high bits and its interpolation can update jiffies itself.
     * Read the shared tick timer directly, without modifying it. */
    static uint64_t ticks = BOOT_TICKS;
    static int64_t last_us;
    uint32_t now, period, count;
    do {
        now = jiffies;
        period = TICK_PRD;
        count = TICK_CNT;
    } while (now != jiffies || period != TICK_PRD);

    /* Unsigned subtraction extends a wrap. Ignore a stale tick sample.
     * At reload the hardware can wrap before the tick interrupt runs. */
    uint32_t delta = now - (uint32_t)ticks;
    if (delta <= INT32_MAX) {
        ticks += delta;
        uint32_t fraction = 0;
        if (period && count <= period) {
            fraction = (uint32_t)(((uint64_t)count * TICK_US) / ((uint64_t)period + 1));
        }
        int64_t us = (int64_t)(ticks - BOOT_TICKS) * TICK_US + fraction;
        if (us > last_us) last_us = us;
    }
    return last_us;
}

int64_t xiaotai_time_us(void)
{
    spin_lock(&s_time_lock);
    const int64_t result = uptime_locked();
    spin_unlock(&s_time_lock);
    return result;
}

/* BR28 gettimeofday() is derived from jiffies, not a UTC source. Keep
 * a boot-local anchor only. Use the tick lock once for the whole snapshot
 * so neither 64-bit field can tear or race a concurrent correction. */
static int64_t s_unix_ms;
static int64_t s_at_us;

bool clock_wall_set(int64_t unix_ms)
{
    if (unix_ms <= XIAOTAI_CLOCK_VALID_AFTER_S * 1000) return false;
    spin_lock(&s_time_lock);
    s_at_us = uptime_locked();
    s_unix_ms = unix_ms;
    spin_unlock(&s_time_lock);
    return true;
}

int64_t clock_wall_ms(void)
{
    spin_lock(&s_time_lock);
    const int64_t base = s_unix_ms;
    if (!base) {
        spin_unlock(&s_time_lock);
        return 0;
    }
    const int64_t elapsed_us = uptime_locked() - s_at_us;
    spin_unlock(&s_time_lock);

    /* Truncate only after subtraction, including updates between ticks. */
    const int64_t elapsed_ms = elapsed_us / 1000;
    return elapsed_ms > INT64_MAX - base ? INT64_MAX : base + elapsed_ms;
}

static void sample_time(void *unused)
{
    (void)unused;
    (void)xiaotai_time_us();
}

bool byle_time_init(void)
{
    /* Single startup caller. Keep sampling even with no application reads.
     * Priority zero allows sleep. The timer lives for the entire boot. */
    static uint16_t timer;
    if (!timer) {
        sample_time(NULL);
        timer = usr_timer_add(NULL, sample_time, 3600000U, 0);
    }
    return timer != 0;
}

/* os_time_dly takes int, but the underlying OSTimeDly takes u16. */
static uint16_t wait_slice(int64_t remaining_us)
{
    if (remaining_us >= (int64_t)UINT16_MAX * TICK_US) return UINT16_MAX;
    return (uint16_t)((remaining_us + TICK_US - 1) / TICK_US);
}

int64_t byle_wait_deadline(uint32_t timeout_ms)
{
    if (!timeout_ms) return 0;
    if (timeout_ms == XIAOTAI_WAIT_FOREVER) return INT64_MAX;
    return xiaotai_time_us() + (int64_t)timeout_ms * 1000;
}

byle_wait_t byle_wait_next(int64_t deadline_us)
{
    if (!deadline_us) return (byle_wait_t){.kind = BYLE_POLL};
    if (deadline_us == INT64_MAX) return (byle_wait_t){.kind = BYLE_FOREVER};
    int64_t remaining = deadline_us - xiaotai_time_us();
    if (remaining <= 0) return (byle_wait_t){.kind = BYLE_EXPIRED};
    return (byle_wait_t){.kind = BYLE_TIMED, .ticks = wait_slice(remaining)};
}

void xiaotai_delay_ms(uint32_t ms)
{
    if (!ms) {
        /* OSTimeDly(0) is a no-op. Rotate the running task within its
         * priority under the kernel lock, then schedule outside the lock. */
        uCOS_ENTER_CRITICAL();
        OS_SchedRoundRobin(OSTCBCur[OS_CPU_ID]);
        uCOS_EXIT_CRITICAL();
        (void)OS_Sched();
        return;
    }

    /* UINT32_MAX is finite for a delay. A partial first tick or an early
     * wake must not end the delay before the monotonic deadline. */
    int64_t remaining = (int64_t)ms * 1000;
    int64_t deadline = xiaotai_time_us() + remaining;
    do {
        os_time_dly(wait_slice(remaining));
        remaining = deadline - xiaotai_time_us();
    } while (remaining > 0);
}
