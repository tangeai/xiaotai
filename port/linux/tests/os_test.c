// SPDX-License-Identifier: MIT
/* Exercise the native port in its own process. Never use the host's simulated
 * clock or change the machine's wall clock. */
#include "xiaotai/port/os.h"
#include "xiaotai/port/clock.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdatomic.h>
#include <pthread.h>
#include <errno.h>
#include <stdio.h>
#include <sys/timex.h>

static atomic_int status = TIME_ERROR;
static atomic_uint samples;
int __wrap_adjtimex(struct timex *value)
{
    assert(!value->modes);
    ++samples;
    int state = atomic_load(&status);
    value->status = state == TIME_ERROR ? STA_UNSYNC : 0;
    return state;
}

static bool no_pi;
int __real_pthread_mutexattr_setprotocol(pthread_mutexattr_t *, int);
int __wrap_pthread_mutexattr_setprotocol(pthread_mutexattr_t *attr, int protocol)
{
    return no_pi ? ENOTSUP : __real_pthread_mutexattr_setprotocol(attr, protocol);
}

static void *not_owner(void *p)
{
    xiaotai_mutex_unlock(p);
    return NULL;
}

static void primitives(void)
{
    xiaotai_signal_t signal;
    assert(xiaotai_signal_init(&signal) == XIAOTAI_OK);
    int64_t now = xiaotai_time_us();
    assert(!xiaotai_signal_take(&signal, 10));
    assert(xiaotai_time_us() - now >= 10000);
    xiaotai_signal_give(&signal);
    xiaotai_signal_give(&signal);
    assert(xiaotai_signal_take(&signal, 0));
    assert(!xiaotai_signal_take(&signal, 0));
    xiaotai_signal_deinit(&signal);

    xiaotai_mutex_t lock;
    assert(xiaotai_mutex_init(&lock) == XIAOTAI_OK);
    assert(xiaotai_mutex_lock(&lock, 0));
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, not_owner, &lock));
    assert(!pthread_join(thread, NULL));
    assert(!xiaotai_mutex_lock(&lock, 1));
    xiaotai_mutex_unlock(&lock);
    assert(xiaotai_mutex_lock(&lock, 1));
    xiaotai_mutex_unlock(&lock);
    xiaotai_mutex_deinit(&lock);

    xiaotai_events_t events;
    assert(xiaotai_events_init(&events) == XIAOTAI_OK);
    xiaotai_events_set(&events, 5U);
    assert(xiaotai_events_wait(&events, 3U, true, true, 0) == 5U);
    assert(xiaotai_events_wait(&events, 3U, false, true, 0) == 5U);
    assert(xiaotai_events_get(&events) == 4U);
    xiaotai_events_clear(&events, 4U);
    assert(!xiaotai_events_get(&events));
    xiaotai_events_deinit(&events);
}

static void queues(void)
{
    xiaotai_queue_t q;
    int a = 11, b = 12, out = 0;
    assert(xiaotai_queue_init(&q, SIZE_MAX, sizeof(a), XIAOTAI_MEM_INTERNAL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_queue_init(&q, 1, sizeof(a), XIAOTAI_MEM_BULK) == XIAOTAI_OK);
    assert(xiaotai_queue_send(&q, &a, 0));
    assert(!xiaotai_queue_send(&q, &b, 0));
    xiaotai_queue_overwrite(&q, &b);
    assert(xiaotai_queue_receive(&q, &out, 0) && out == b);
    assert(xiaotai_queue_send(&q, &a, 0));
    xiaotai_queue_reset(&q);
    assert(!xiaotai_queue_count(&q));
    assert(!xiaotai_queue_receive(&q, &out, 0));
    xiaotai_queue_deinit(&q);
}

static void memory(void)
{
    assert(!xiaotai_mem_has_external());
    assert(!xiaotai_mem_alloc(XIAOTAI_MEM_DMA, 8));
    assert(!xiaotai_mem_aligned(XIAOTAI_MEM_INTERNAL, 3, 8));
    void *p = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, 64, 8);
    assert(p && (uintptr_t)p % 64 == 0 && !xiaotai_mem_is_external(p));
    xiaotai_mem_free(p);
    assert(!xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, SIZE_MAX, 16));
    xiaotai_mem_failure_t failure;
    xiaotai_mem_failure(&failure);
    assert(!failure.installed && failure.error == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!failure.has_first && !failure.failures && !failure.requested_size);
    xiaotai_mem_rtc_stats_t rtc;
    assert(xiaotai_mem_rtc_stats(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_mem_rtc_stats(&rtc) == XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_mem_sample();
    xiaotai_mem_stats_t boot;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &boot);
    xiaotai_mem_watermarks_start();
    xiaotai_mem_sample();
    xiaotai_mem_stats_t a, b;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &a);
    xiaotai_mem_watermarks_start();
    xiaotai_mem_stats(XIAOTAI_MEM_BULK, &b);
    assert(boot.samples && a.samples == boot.samples + 1U && a.minimum_free <= boot.minimum_free);
    assert(a.total && a.minimum_free <= a.free && a.free <= a.total);
    assert(a.samples && a.samples == b.samples && b.minimum_free <= a.minimum_free);
    xiaotai_mem_sample();
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &b);
    assert(b.samples == a.samples + 1U);
}

int main(void)
{
    primitives();
    queues();
    memory();
    no_pi = true;
    xiaotai_mutex_t fallback;
    assert(xiaotai_mutex_init(&fallback) == XIAOTAI_OK);
    no_pi = false;
    assert(xiaotai_mutex_lock(&fallback, 20));
    xiaotai_mutex_unlock(&fallback);
    xiaotai_mutex_deinit(&fallback);
    static const char *const servers[] = {"system"};
    const xiaotai_clock_config_t cfg = {.servers = servers, .server_count = 1};
    assert(xiaotai_clock_init(&cfg) == XIAOTAI_OK);
    assert(!xiaotai_clock_synced());
    assert(xiaotai_clock_sync(0) == XIAOTAI_ERR_TIMEOUT);
    /* Poll-only callers must progress without calling synced() or sync(n).
     * Deliberately defer TIME_OK so elapsed time is not a clock correction. */
    for (unsigned i = 0; !samples && i < 500; ++i) xiaotai_delay_ms(2);
    assert(samples);
    assert(xiaotai_clock_sync(10) == XIAOTAI_ERR_TIMEOUT);
    assert(!xiaotai_clock_synced());
    xiaotai_delay_ms(160);
    status = TIME_OK;
    xiaotai_err_t result = XIAOTAI_ERR_TIMEOUT;
    for (unsigned i = 0; i < 500 && result == XIAOTAI_ERR_TIMEOUT; ++i) {
        result = xiaotai_clock_sync(0);
        if (result == XIAOTAI_ERR_TIMEOUT) xiaotai_delay_ms(4);
    }
    assert(result == XIAOTAI_OK);
    assert(xiaotai_clock_synced());
    assert(xiaotai_clock_synced());
    xiaotai_clock_stats_t stats;
    for (unsigned i = 0; i < 500; ++i) {
        xiaotai_clock_stats(&stats);
        if (!stats.running) break;
        xiaotai_delay_ms(2);
    }
    assert(!stats.running);
    assert(stats.starts == 1 && stats.syncs == 1 && stats.timeouts == 1);
    assert(stats.last_step_ms > -100 && stats.last_step_ms < 100);
    xiaotai_clock_fields_t fields;
    assert(xiaotai_clock_local(INT64_C(1704067200000), &fields) == XIAOTAI_OK);
    assert(xiaotai_clock_set_unix_ms(0) == XIAOTAI_ERR_INVALID_ARG);
    puts("native Linux: signals, owners, queues, events, memory and clock passed");
    return 0;
}
