// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>
#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"

enum { RESTART_DELAY_MS = 5, WAIT_MS = 1000 };

static atomic_bool s_use_virtual_clock;
static atomic_int_fast64_t s_virtual_now_us;

static xiaotai_signal_t s_job_done;
static xiaotai_signal_t s_restarting_seen;
static xiaotai_signal_t s_restarted;
static const char *s_expected_reason;
static atomic_uint s_restarting_count;
static atomic_uint s_restarted_count;

int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    if (atomic_load_explicit(&s_use_virtual_clock, memory_order_acquire)) {
        return atomic_load_explicit(&s_virtual_now_us, memory_order_acquire);
    }
    return __real_xiaotai_time_us();
}

static void on_restarting(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    assert(xiaotai_on_owner());
    assert(strcmp(event->name, XIAOTAI_EVENT_RESTARTING) == 0);
    assert(event->args.value == RESTART_DELAY_MS);
    assert(s_expected_reason != NULL && strcmp(event->args.text, s_expected_reason) == 0);
    atomic_fetch_add_explicit(&s_restarting_count, 1U, memory_order_relaxed);
    xiaotai_signal_give(&s_restarting_seen);
}

static void on_restart(void)
{
    atomic_fetch_add_explicit(&s_restarted_count, 1U, memory_order_relaxed);
    xiaotai_signal_give(&s_restarted);
}

static xiaotai_err_t init_fixture(void)
{
    return xiaotai_event_subscribe(XIAOTAI_EVENT_RESTARTING, on_restarting, NULL);
}

static void job_orderly_at_zero(void *ctx)
{
    (void)ctx;
    assert(xiaotai_on_owner() && xiaotai_time_us() == 0);
    assert(xiaotai_restart_request("zero-orderly", 0) == XIAOTAI_OK);
    assert(xiaotai_restart_pending());
    xiaotai_signal_give(&s_job_done);
}

static void timer_orderly_at_zero(void *ctx)
{
    (void)ctx;
    assert(xiaotai_on_owner() && xiaotai_time_us() == 0);
    assert(xiaotai_restart_request("zero-timer", 0) == XIAOTAI_OK);
    assert(xiaotai_restart_pending());
    xiaotai_signal_give(&s_job_done);
}

static void job_arm_timer_at_zero(void *ctx)
{
    (void)ctx;
    uint32_t timer_id = 0;
    assert(xiaotai_on_owner() && xiaotai_time_us() == 0);
    assert(xiaotai_timer_start(0, timer_orderly_at_zero, NULL, &timer_id) == XIAOTAI_OK);
    assert(timer_id != 0U);
}

static void job_direct_at_zero(void *ctx)
{
    (void)ctx;
    assert(xiaotai_on_owner() && xiaotai_time_us() == 0);
    assert(xiaotai_restart_request_direct("zero-direct") == XIAOTAI_OK);
    assert(xiaotai_restart_pending());
    assert(!xiaotai_quiesced());
    xiaotai_signal_give(&s_job_done);
}

static void run_scenario(const char *reason, void (*trigger)(void *), bool expect_quiesced)
{
    static const xiaotai_module_t mod = {.name = "restart_zero", .init = init_fixture};
    static const xiaotai_module_t *const modules[] = {&mod};
    const xiaotai_framework_config_t cfg = {
        .modules = modules,
        .module_count = 1,
        .restart_delay_ms = RESTART_DELAY_MS,
        .restart = on_restart,
    };

    s_expected_reason = reason;
    atomic_store_explicit(&s_restarting_count, 0U, memory_order_relaxed);
    atomic_store_explicit(&s_restarted_count, 0U, memory_order_relaxed);
    atomic_store_explicit(&s_virtual_now_us, 0, memory_order_release);
    atomic_store_explicit(&s_use_virtual_clock, true, memory_order_release);

    assert(xiaotai_framework_start(&cfg) == XIAOTAI_OK);
    assert(xiaotai_run(trigger, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_job_done, WAIT_MS));

    /* At virtual time 0, restart_arm(0) writes due_us == 0. The restart timer
     * must still be recognized as armed by both timers_run() and timers_wait_ms(). */
    assert(xiaotai_signal_take(&s_restarting_seen, 300));
    assert(atomic_load_explicit(&s_restarting_count, memory_order_relaxed) == 1U);
    assert(xiaotai_quiesced() == expect_quiesced);

    /* Restart delay has not elapsed while clock stays at 0. */
    assert(!xiaotai_signal_take(&s_restarted, 20));
    assert(atomic_load_explicit(&s_restarted_count, memory_order_relaxed) == 0U);

    /* Advance virtual clock to the exact delay deadline and confirm restart runs. */
    atomic_store_explicit(&s_virtual_now_us, (int64_t)RESTART_DELAY_MS * 1000, memory_order_release);
    assert(xiaotai_signal_take(&s_restarted, WAIT_MS));
    assert(atomic_load_explicit(&s_restarted_count, memory_order_relaxed) == 1U);

    xiaotai_framework_reset();
    atomic_store_explicit(&s_use_virtual_clock, false, memory_order_release);
}

int main(void)
{
    assert(xiaotai_kv_init() == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_job_done) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_restarting_seen) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&s_restarted) == XIAOTAI_OK);

    run_scenario("zero-orderly", job_orderly_at_zero, true);
    run_scenario("zero-timer", job_arm_timer_at_zero, true);
    run_scenario("zero-direct", job_direct_at_zero, false);

    xiaotai_signal_deinit(&s_restarted);
    xiaotai_signal_deinit(&s_restarting_seen);
    xiaotai_signal_deinit(&s_job_done);
    return 0;
}
