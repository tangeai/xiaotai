// SPDX-License-Identifier: MIT
/* The board's time daemon owns NTP. Observe the real wall clock through the
 * common 3.0 gate. Never unset TZ, change the RTC or spawn a second daemon on
 * boot. A deliberate call of xiaotai_clock_set_unix_ms is the sole writer. */
#include "clock_internal.h"
#include <stdatomic.h>
#include <time.h>
#include <errno.h>

static atomic_int phase;
static atomic_llong before;
enum { STOPPED, REQUESTED, WATCHING, DELIVERING };
int64_t clock_wall_ms(void)
{
    struct timespec ts;
    return clock_gettime(CLOCK_REALTIME,&ts) ? 0 : (int64_t)ts.tv_sec*1000+ts.tv_nsec/1000000;
}
bool clock_wall_set(int64_t ms)
{
    if (ms<=XIAOTAI_CLOCK_VALID_AFTER_S*1000) return false;
    struct timespec ts={.tv_sec=(time_t)(ms/1000),.tv_nsec=(long)(ms%1000)*1000000L};
    return (int64_t)ts.tv_sec==ms/1000 && !clock_settime(CLOCK_REALTIME,&ts);
}
uint32_t clock_service_budget(size_t servers) { (void)servers; return 15000; }
bool clock_service_start(const clock_servers_t *servers,bool release_after_start)
{
    (void)servers;
    (void)release_after_start;
    atomic_store(&before,clock_wall_ms());
    atomic_store(&phase,REQUESTED);
    return true;
}
void clock_service_poll(void)
{
    int expected=REQUESTED;
    if (atomic_compare_exchange_strong(&phase,&expected,DELIVERING)) {
        clock_service_started(true);
        atomic_store(&phase,WATCHING);
    }
    int64_t now=clock_wall_ms();
    if (now<=XIAOTAI_CLOCK_VALID_AFTER_S*1000) return;
    expected=WATCHING;
    if (atomic_compare_exchange_strong(&phase,&expected,DELIVERING)) {
        if (clock_service_answer(atomic_load(&before),now)) {
            atomic_store(&phase,STOPPED);
            clock_service_stopped();
        } else atomic_store(&phase,STOPPED);
    }
}
void clock_service_wait_timed_out(void) { /* the OS time service remains active */ }
bool clock_parallel_probe(const clock_servers_t *servers,int64_t *ms,uint32_t *invalid)
{
    (void)servers;
    *invalid=0;
    *ms=clock_wall_ms();
    return false; /* no independent network probe on Linux */
}
