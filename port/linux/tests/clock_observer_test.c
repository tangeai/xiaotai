// SPDX-License-Identifier: MIT
/* Replay an invalid second wall-clock read and two distinct sync edges.
 * Only the observer thread receives artificial realtime samples. */
#include "xiaotai/port/clock.h"
#include "xiaotai/port/os.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/timex.h>
#include <time.h>

static atomic_uint polls;
static _Thread_local unsigned realtime_reads;
static _Thread_local bool first;

int __wrap_adjtimex(struct timex *value)
{
    assert(!value->modes);
    unsigned n = ++polls;
    realtime_reads = 0;
    first = n == 1;
    value->status = n == 4 ? STA_UNSYNC : 0;
    return n == 4 ? TIME_ERROR : TIME_OK;
}

int __real_clock_gettime(clockid_t, struct timespec *);
int __wrap_clock_gettime(clockid_t id, struct timespec *ts)
{
    if (id == CLOCK_REALTIME && first && ++realtime_reads == 2) {
        *ts = (struct timespec){0};
        return 0;
    }
    return __real_clock_gettime(id, ts);
}

int main(void)
{
    static const char *const servers[] = {"system"};
    const xiaotai_clock_config_t cfg = {.servers = servers, .server_count = 1, .keep_running = true};
    assert(xiaotai_clock_init(&cfg) == XIAOTAI_OK);
    assert(xiaotai_clock_sync(0) == XIAOTAI_ERR_TIMEOUT);
    for (unsigned i = 0; polls < 6 && i < 1000; ++i) xiaotai_delay_ms(4);
    xiaotai_clock_stats_t stats;
    xiaotai_clock_stats(&stats);
    assert(stats.invalid == 1);
    assert(polls >= 6 && stats.running && stats.starts == 1);
    assert(stats.syncs == 2 && xiaotai_clock_synced());
    puts("clock: rollback during confirmation, observer recovery and distinct sync edges passed");
    return 0;
}
