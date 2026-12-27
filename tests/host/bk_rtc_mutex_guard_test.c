// SPDX-License-Identifier: MIT
/* Host ASan+UBSan unit tests for BK7258 TiRTC mutex leak guard state machine. */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bk_rtc_mutex_guard_core.h"

typedef struct {
    bk_rtc_mutex_guard_t guard;
    uintptr_t next_handle;
    uint32_t real_init_calls;
    uint32_t real_deinit_calls;
    int force_init_fail;
    int force_deinit_fail;
    bool force_null_handle;
} test_env_t;

static void env_init(test_env_t *e)
{
    memset(e, 0, sizeof(*e));
    bk_rtc_mutex_guard_init(&e->guard);
    e->next_handle = 0x20001000U;
}

static int sim_init_mutex(test_env_t *e, void *task, void **slot)
{
    if (!slot) {
        ++e->real_init_calls;
        return -1;
    }
    if (bk_rtc_mutex_guard_try_reuse(&e->guard, task, (void *)slot, *slot)) {
        return 0;
    }
    ++e->real_init_calls;
    if (e->force_init_fail) {
        return -1;
    }
    if (e->force_null_handle) {
        *slot = NULL;
        return 0;
    }
    *slot = (void *)e->next_handle;
    e->next_handle += 128U;
    (void)bk_rtc_mutex_guard_record(&e->guard, task, (void *)slot, *slot);
    return 0;
}

static int sim_deinit_mutex(test_env_t *e, void **slot)
{
    if (!slot) {
        ++e->real_deinit_calls;
        return -1;
    }
    (void)bk_rtc_mutex_guard_untrack(&e->guard, (void *)slot, *slot);
    ++e->real_deinit_calls;
    if (e->force_deinit_fail) {
        return -1;
    }
    *slot = NULL;
    return 0;
}

/* 1. Normal init + deinit + init cycle (e.g. _cache_lock or upstream-fixed SDK). */
static void test_normal_init_deinit_recreates(void)
{
    test_env_t e;
    env_init(&e);
    void *t1 = (void *)(uintptr_t)0x1001U;
    void *cache_lock = NULL;

    assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
    assert(sim_init_mutex(&e, t1, &cache_lock) == 0);
    bk_rtc_mutex_guard_leave(&e.guard, t1);

    void *first = cache_lock;
    assert(first != NULL);
    assert(e.real_init_calls == 1U);
    assert(e.guard.reuse_hits == 0U);
    assert(e.guard.active_count == 1U);

    assert(sim_deinit_mutex(&e, &cache_lock) == 0);
    assert(cache_lock == NULL);
    assert(e.real_deinit_calls == 1U);
    assert(e.guard.active_count == 0U);
    assert(e.guard.tracked_clears == 1U);

    assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
    assert(sim_init_mutex(&e, t1, &cache_lock) == 0);
    bk_rtc_mutex_guard_leave(&e.guard, t1);

    assert(cache_lock != NULL && cache_lock != first);
    assert(e.real_init_calls == 2U);
    assert(e.guard.reuse_hits == 0U);
    assert(e.guard.active_count == 1U);

    assert(sim_deinit_mutex(&e, &cache_lock) == 0);
    assert(e.guard.active_count == 0U);
}

/* 2. Missing deinit across repeated init cycles (_sig_refresh_lock pattern). */
static void test_leaked_mutex_reused_across_cycles(void)
{
    test_env_t e;
    env_init(&e);
    void *t1 = (void *)(uintptr_t)0x1001U;
    void *sig_refresh_lock = NULL;

    void *original = NULL;
    for (unsigned i = 0U; i < 50U; ++i) {
        assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
        assert(sim_init_mutex(&e, t1, &sig_refresh_lock) == 0);
        bk_rtc_mutex_guard_leave(&e.guard, t1);
        if (i == 0U) {
            original = sig_refresh_lock;
            assert(original != NULL);
        } else {
            assert(sig_refresh_lock == original);
        }
    }

    assert(e.real_init_calls == 1U);
    assert(e.guard.reuse_hits == 49U);
    assert(e.guard.active_count == 1U);
    assert(e.guard.tracked_inserts == 1U);
}

/* 3. Realistic TiRtcInit/TiRtcUninit mix: _cache_lock + _sig_refresh_lock + _conn_lock. */
static void test_mixed_tirtc_lifecycle_and_upstream_retirement(void)
{
    test_env_t e;
    env_init(&e);
    void *t1 = (void *)(uintptr_t)0x1001U;
    void *cache_lock = NULL;
    void *sig_refresh_lock = NULL;
    void *conn_lock = NULL;
    bool conn_inited = false;

    void *sig_first = NULL;
    void *conn_first = NULL;

    for (unsigned i = 0U; i < 20U; ++i) {
        assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
        assert(sim_init_mutex(&e, t1, &cache_lock) == 0);
        assert(sim_init_mutex(&e, t1, &sig_refresh_lock) == 0);
        if (!conn_inited) {
            assert(sim_init_mutex(&e, t1, &conn_lock) == 0);
            conn_inited = true;
            conn_first = conn_lock;
        }
        bk_rtc_mutex_guard_leave(&e.guard, t1);

        if (i == 0U) sig_first = sig_refresh_lock;
        assert(sig_refresh_lock == sig_first);
        assert(conn_lock == conn_first);
        assert(e.guard.active_count == 3U);

        /* TiRtcUninit only deinits _cache_lock in v2.6.3. */
        assert(sim_deinit_mutex(&e, &cache_lock) == 0);
        assert(e.guard.active_count == 2U);
    }

    assert(e.real_init_calls == 22U); /* 20 cache + 1 sig_refresh + 1 conn */
    assert(e.real_deinit_calls == 20U);
    assert(e.guard.reuse_hits == 19U);

    /* Simulate upstream SDK fix where TiRtcUninit also deinits _sig_refresh_lock. */
    assert(sim_deinit_mutex(&e, &sig_refresh_lock) == 0);
    assert(sig_refresh_lock == NULL);
    assert(e.guard.active_count == 1U); /* only _conn_lock remains */

    const uint32_t hits_before = e.guard.reuse_hits;
    for (unsigned i = 0U; i < 5U; ++i) {
        assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
        assert(sim_init_mutex(&e, t1, &cache_lock) == 0);
        assert(sim_init_mutex(&e, t1, &sig_refresh_lock) == 0);
        bk_rtc_mutex_guard_leave(&e.guard, t1);

        assert(sim_deinit_mutex(&e, &cache_lock) == 0);
        assert(sim_deinit_mutex(&e, &sig_refresh_lock) == 0);
    }
    /* Guard becomes a pure no-op once upstream pairs deinit properly. */
    assert(e.guard.reuse_hits == hits_before);
    assert(e.guard.active_count == 1U);
}

/* 4. Uninitialized / dirty pointer values must NEVER be falsely reused. */
static void test_dirty_value_immunity(void)
{
    test_env_t e;
    env_init(&e);
    void *t1 = (void *)(uintptr_t)0x1001U;
    void *dirty_stack_mutex = (void *)(uintptr_t)0xdeadbeefU;

    assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
    assert(sim_init_mutex(&e, t1, &dirty_stack_mutex) == 0);
    bk_rtc_mutex_guard_leave(&e.guard, t1);

    assert(dirty_stack_mutex != (void *)(uintptr_t)0xdeadbeefU);
    assert(e.real_init_calls == 1U);
    assert(e.guard.reuse_hits == 0U);
    assert(e.guard.active_count == 1U);

    /* Even if slot IS tracked, if its stored handle was clobbered to a different value,
     * reuse MUST NOT trigger; real_init runs and updates the slot in place without duplication. */
    void *orig = dirty_stack_mutex;
    dirty_stack_mutex = (void *)(uintptr_t)0xbadc0de0U;
    assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
    assert(sim_init_mutex(&e, t1, &dirty_stack_mutex) == 0);
    bk_rtc_mutex_guard_leave(&e.guard, t1);

    assert(dirty_stack_mutex != orig);
    assert(dirty_stack_mutex != (void *)(uintptr_t)0xbadc0de0U);
    assert(e.real_init_calls == 2U);
    assert(e.guard.reuse_hits == 0U);
    assert(e.guard.active_count == 1U);
}

/* 5. Concurrent other-task calls must always pass through untouched. */
static void test_other_task_concurrency_isolation(void)
{
    test_env_t e;
    env_init(&e);
    void *t1 = (void *)(uintptr_t)0x1001U;
    void *t2 = (void *)(uintptr_t)0x2002U;
    void *sig_lock = NULL;
    void *other_lock = NULL;

    /* T1 establishes tracked entry for sig_lock. */
    assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
    assert(sim_init_mutex(&e, t1, &sig_lock) == 0);
    bk_rtc_mutex_guard_leave(&e.guard, t1);
    void *h1 = sig_lock;
    assert(e.real_init_calls == 1U);

    /* T1 enters scope again; T2 runs concurrently. */
    assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
    /* T2 trying to enter scope must be rejected without disturbing T1. */
    assert(!bk_rtc_mutex_guard_enter(&e.guard, t2));
    assert(e.guard.owner_task == t1 && e.guard.depth == 1U);

    /* T2 creating its own mutex passes through and is NOT recorded. */
    assert(sim_init_mutex(&e, t2, &other_lock) == 0);
    assert(e.real_init_calls == 2U);
    assert(e.guard.active_count == 1U);

    /* T2 even calling init on the same slot address while T1 owns scope must NOT reuse. */
    assert(!bk_rtc_mutex_guard_try_reuse(&e.guard, t2, (void *)&sig_lock, h1));
    assert(!bk_rtc_mutex_guard_record(&e.guard, t2, (void *)&other_lock, other_lock));

    /* T2 calling leave must NOT clear T1's scope. */
    bk_rtc_mutex_guard_leave(&e.guard, t2);
    assert(e.guard.owner_task == t1 && e.guard.depth == 1U);

    /* T1 itself still reuses sig_lock cleanly. */
    assert(sim_init_mutex(&e, t1, &sig_lock) == 0);
    assert(sig_lock == h1);
    assert(e.guard.reuse_hits == 1U);

    bk_rtc_mutex_guard_leave(&e.guard, t1);
    assert(e.guard.owner_task == NULL && e.guard.depth == 0U);

    /* Sequential cross-task reuse: after T1 leaves scope, T2 entering TiRtcInit
     * must still reuse the tracked sig_lock handle. */
    assert(bk_rtc_mutex_guard_enter(&e.guard, t2));
    assert(sim_init_mutex(&e, t2, &sig_lock) == 0);
    assert(sig_lock == h1);
    assert(e.real_init_calls == 2U);
    assert(e.guard.reuse_hits == 2U);
    bk_rtc_mutex_guard_leave(&e.guard, t2);
    assert(e.guard.owner_task == NULL && e.guard.depth == 0U);
}

/* 6. Nested enter/leave on same task, scope exit pass-through, and init failure handling. */
static void test_nesting_and_init_failure(void)
{
    test_env_t e;
    env_init(&e);
    void *t1 = (void *)(uintptr_t)0x1001U;
    void *m1 = NULL;
    void *m2 = NULL;

    assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
    assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
    assert(e.guard.depth == 2U);

    assert(sim_init_mutex(&e, t1, &m1) == 0);
    void *h1 = m1;

    /* Leaving once keeps depth=1, still in scope. */
    bk_rtc_mutex_guard_leave(&e.guard, t1);
    assert(e.guard.depth == 1U);
    assert(sim_init_mutex(&e, t1, &m1) == 0);
    assert(m1 == h1 && e.guard.reuse_hits == 1U);

    /* Failed real_init or NULL output must not be recorded. */
    e.force_init_fail = 1;
    assert(sim_init_mutex(&e, t1, &m2) != 0);
    e.force_init_fail = 0;
    assert(e.guard.active_count == 1U);

    e.force_null_handle = true;
    assert(sim_init_mutex(&e, t1, &m2) == 0);
    e.force_null_handle = false;
    assert(e.guard.active_count == 1U);

    /* Leaving outer scope disables reuse. */
    bk_rtc_mutex_guard_leave(&e.guard, t1);
    assert(e.guard.depth == 0U && e.guard.owner_task == NULL);

    /* Outside scope, init passes through even on a tracked slot. */
    assert(sim_init_mutex(&e, t1, &m1) == 0);
    assert(m1 != h1);
    assert(e.guard.reuse_hits == 1U);
}

/* 7. Deinit clears tracking BEFORE real_deinit (safe even if real_deinit fails). */
static void test_deinit_failure_does_not_reuse_stale_handle(void)
{
    test_env_t e;
    env_init(&e);
    void *t1 = (void *)(uintptr_t)0x1001U;
    void *m = NULL;

    assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
    assert(sim_init_mutex(&e, t1, &m) == 0);
    bk_rtc_mutex_guard_leave(&e.guard, t1);
    void *h1 = m;

    /* Simulate real_deinit failing while leaving *m non-NULL. */
    e.force_deinit_fail = 1;
    assert(sim_deinit_mutex(&e, &m) != 0);
    e.force_deinit_fail = 0;
    assert(m == h1);
    assert(e.guard.active_count == 0U);

    /* Next init MUST NOT reuse h1 because untrack already cleared it before real_deinit. */
    assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
    assert(sim_init_mutex(&e, t1, &m) == 0);
    bk_rtc_mutex_guard_leave(&e.guard, t1);
    assert(m != h1);
    assert(e.real_init_calls == 2U);
    assert(e.guard.reuse_hits == 0U);

    /* Untracked or mismatched-handle deinit must not remove valid entries. */
    void *other = (void *)(uintptr_t)0x9999U;
    assert(!bk_rtc_mutex_guard_untrack(&e.guard, (void *)&other, other));
    assert(!bk_rtc_mutex_guard_untrack(&e.guard, (void *)&m, (void *)(uintptr_t)0x1234U));
    assert(!bk_rtc_mutex_guard_untrack(&e.guard, (void *)&m, NULL));
    assert(e.guard.active_count == 1U);
}

/* 8. Table overflow degrades safely to pass-through and recovers when a slot frees. */
static void test_table_overflow_degradation(void)
{
    test_env_t e;
    env_init(&e);
    void *t1 = (void *)(uintptr_t)0x1001U;
    void *slots[BK_RTC_MUTEX_GUARD_SLOTS + 2U];
    memset(slots, 0, sizeof(slots));

    assert(bk_rtc_mutex_guard_enter(&e.guard, t1));
    for (unsigned i = 0U; i < BK_RTC_MUTEX_GUARD_SLOTS; ++i) {
        assert(sim_init_mutex(&e, t1, &slots[i]) == 0);
    }
    assert(e.guard.active_count == BK_RTC_MUTEX_GUARD_SLOTS);
    assert(e.guard.table_overflows == 0U);

    /* Extra slot overflows gracefully: init still succeeds, table stays intact. */
    assert(sim_init_mutex(&e, t1, &slots[BK_RTC_MUTEX_GUARD_SLOTS]) == 0);
    assert(slots[BK_RTC_MUTEX_GUARD_SLOTS] != NULL);
    assert(e.guard.active_count == BK_RTC_MUTEX_GUARD_SLOTS);
    assert(e.guard.table_overflows == 1U);

    /* Calling init again on overflowed slot passes through (not in table). */
    void *prev_extra = slots[BK_RTC_MUTEX_GUARD_SLOTS];
    assert(sim_init_mutex(&e, t1, &slots[BK_RTC_MUTEX_GUARD_SLOTS]) == 0);
    assert(slots[BK_RTC_MUTEX_GUARD_SLOTS] != prev_extra);
    assert(e.guard.table_overflows == 2U);

    /* Freeing one tracked slot makes room for a new slot. */
    assert(sim_deinit_mutex(&e, &slots[0]) == 0);
    assert(e.guard.active_count == BK_RTC_MUTEX_GUARD_SLOTS - 1U);

    assert(sim_init_mutex(&e, t1, &slots[BK_RTC_MUTEX_GUARD_SLOTS + 1U]) == 0);
    assert(e.guard.active_count == BK_RTC_MUTEX_GUARD_SLOTS);
    void *tracked_new = slots[BK_RTC_MUTEX_GUARD_SLOTS + 1U];
    assert(sim_init_mutex(&e, t1, &slots[BK_RTC_MUTEX_GUARD_SLOTS + 1U]) == 0);
    assert(slots[BK_RTC_MUTEX_GUARD_SLOTS + 1U] == tracked_new);
    assert(e.guard.reuse_hits == 1U);

    bk_rtc_mutex_guard_leave(&e.guard, t1);
}

/* 9. NULL arguments and early-boot NULL task handle defense. */
static void test_null_and_early_boot_defense(void)
{
    test_env_t e;
    env_init(&e);
    void *slot = NULL;
    void *h = (void *)(uintptr_t)0x3000U;

    bk_rtc_mutex_guard_init(NULL);
    assert(!bk_rtc_mutex_guard_enter(NULL, h));
    assert(!bk_rtc_mutex_guard_enter(&e.guard, NULL));
    assert(e.guard.depth == 0U && e.guard.owner_task == NULL);

    bk_rtc_mutex_guard_leave(NULL, h);
    bk_rtc_mutex_guard_leave(&e.guard, NULL);
    bk_rtc_mutex_guard_leave(&e.guard, h); /* leave when depth==0 */

    assert(!bk_rtc_mutex_guard_try_reuse(NULL, h, &slot, h));
    assert(!bk_rtc_mutex_guard_try_reuse(&e.guard, NULL, &slot, h));
    assert(!bk_rtc_mutex_guard_try_reuse(&e.guard, h, NULL, h));
    assert(!bk_rtc_mutex_guard_try_reuse(&e.guard, h, &slot, NULL));

    assert(!bk_rtc_mutex_guard_record(NULL, h, &slot, h));
    assert(!bk_rtc_mutex_guard_record(&e.guard, NULL, &slot, h));
    assert(!bk_rtc_mutex_guard_record(&e.guard, h, NULL, h));
    assert(!bk_rtc_mutex_guard_record(&e.guard, h, &slot, NULL));

    assert(!bk_rtc_mutex_guard_untrack(NULL, &slot, h));
    assert(!bk_rtc_mutex_guard_untrack(&e.guard, NULL, h));
    assert(!bk_rtc_mutex_guard_untrack(&e.guard, &slot, NULL));
}

int main(void)
{
    test_normal_init_deinit_recreates();
    test_leaked_mutex_reused_across_cycles();
    test_mixed_tirtc_lifecycle_and_upstream_retirement();
    test_dirty_value_immunity();
    test_other_task_concurrency_isolation();
    test_nesting_and_init_failure();
    test_deinit_failure_does_not_reuse_stale_handle();
    test_table_overflow_degradation();
    test_null_and_early_boot_defense();
    printf("bk_rtc_mutex_guard_test: all 9 suites passed\n");
    return 0;
}
