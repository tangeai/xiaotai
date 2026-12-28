// SPDX-License-Identifier: MIT
#include "cloud_link.h"
#include "cloud_stub.h"
#include "xiaotai/port/os.h"
#include "xiaotai/preferences.h"
#include <assert.h>
#include <string.h>

static xiaotai_signal_t owner_done, blocked;
static cloud_link link;
static atomic_uint reports, sleeps;
static _Thread_local bool reporting, cold;
enum { STARTERS = 12 };
static atomic_uint queued, returned, seen;
static xiaotai_signal_t release_init;

void __real_xiaotai_critical_init(xiaotai_critical_t *);
void __wrap_xiaotai_critical_init(xiaotai_critical_t *lock)
{
    if (cold) {
        xiaotai_signal_give(&blocked);
        assert(xiaotai_signal_take(&release_init, 2000));
    }
    __real_xiaotai_critical_init(lock);
}

/* A cold contender on an external stack must not need a private mutex. */
xiaotai_err_t __real_xiaotai_mutex_init(xiaotai_mutex_t *);
xiaotai_err_t __wrap_xiaotai_mutex_init(xiaotai_mutex_t *mu)
{
    if (cold && queued < STARTERS - 1) return XIAOTAI_ERR_NO_MEM;
    return __real_xiaotai_mutex_init(mu);
}

static void first_call(void *ctx)
{
    xiaotai_task_t self;
    assert(!xiaotai_task_borrow_current(&self));
    xiaotai_task_notify(&self);
    cold = true;
    if (ctx) {
        xiaotai_preferences_stats_t stats;
        xiaotai_preferences_stats(&stats);
        assert(!stats.loads && !stats.stores);
    } else {
        const uint64_t n = business_generation(1);
        assert(n && n <= STARTERS);
        atomic_fetch_or(&seen, 1U << (n - 1));
    }
    cold = false;
    assert(xiaotai_task_wait_notify(0));
    if (++returned == STARTERS) xiaotai_signal_give(&owner_done);
    xiaotai_task_exit();
}

static void concurrent_start(void *ctx)
{
    queued = returned = 0;
    for (unsigned i = 0; i < STARTERS; ++i) {
        xiaotai_task_t task;
        assert(!xiaotai_task_create(&(xiaotai_task_config_t){
            .name = "cold", .entry = first_call, .arg = ctx, .stack_bytes = 32768,
            .stack = XIAOTAI_MEM_BULK, .priority = 3, .core = XIAOTAI_CORE_ANY}, &task));
        if (!i) assert(xiaotai_signal_take(&blocked, 1000));
    }
    assert(xiaotai_signal_take(&blocked, 1000) && !returned);
    xiaotai_signal_give(&release_init);
    assert(xiaotai_signal_take(&owner_done, 1000));
    assert(queued == STARTERS - 1 && seen == (1U << STARTERS) - 1);
}

xiaotai_err_t __real_xiaotai_event_emit(const char *, const xiaotai_args_t *, const void *, size_t);
xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args,
                                        const void *data, size_t size)
{
    if (strcmp(name, LINK_FAILED)) return __real_xiaotai_event_emit(name, args, data, size);
    assert(((const xiaotai_cloud_service_rtc_event *)data)->generation == generation);
    ++reports;
    reporting = true;
    return XIAOTAI_ERR_NO_MEM;
}

void __real_xiaotai_delay_ms(uint32_t);
void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    assert(!cold);
    if (reporting) { reporting = false; xiaotai_signal_give(&blocked); }
    if (ms == 10 || ms == 20) ++sleeps;
    __real_xiaotai_delay_ms(ms);
}

bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *sig, uint32_t ms)
{
    if (cold && sig != &release_init && ++queued == STARTERS - 1) xiaotai_signal_give(&blocked);
    if (!reporting) return __real_xiaotai_signal_take(sig, ms);
    reporting = false;
    (void)__real_xiaotai_signal_take(sig, 0);
    /* Stretch queue backoff. Only ending the generation can release it. */
    xiaotai_signal_give(&blocked);
    assert(__real_xiaotai_signal_take(sig, 2000));
    return true;
}

static void change(void *ctx)
{
    if (ctx) {
        link = (cloud_link){.session = fixture_session, .generation = business_generation(1), .dial = true};
        link.ref.opaque[0] = 42;
        link.ref.opaque[1] = 17;
        assert(!cloud_link_begin(&link));
    } else cloud_link_end(&link);
    xiaotai_signal_give(&owner_done);
}

static void ready(void *ctx)
{
    (void)ctx;
    link.ready = true;
    cloud_link_update(&link);
    xiaotai_signal_give(&owner_done);
}

static void owner(void (*fn)(void *), void *ctx)
{
    assert(!xiaotai_run(fn, ctx) && xiaotai_signal_take(&owner_done, 1000));
}

int main(void)
{
    assert(!xiaotai_signal_init(&owner_done) && !xiaotai_signal_init(&blocked));
    assert(!xiaotai_signal_init(&release_init));
    concurrent_start(NULL);
    concurrent_start(&link);
    xiaotai_signal_deinit(&release_init);
    reject_connect = true;
    for (unsigned cycle = 0; cycle < 4; ++cycle) {
        assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){0}));
        for (unsigned i = 0; i < 8; ++i) {
            owner(change, &link);
            owner(ready, NULL);
            assert(xiaotai_signal_take(&blocked, 1000));
            owner(change, NULL);
            unsigned target = 3 * (cycle * 8 + i + 1);
            for (int n = 0; drains < target && n < 1000; ++n) xiaotai_delay_ms(1);
            assert(drains == target && !sleeps);
        }
        xiaotai_framework_reset();
        assert(starts == connects && reports >= starts && drains == 3 * starts);
    }
    xiaotai_signal_deinit(&owner_done);
    xiaotai_signal_deinit(&blocked);
}
