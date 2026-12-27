/* SPDX-License-Identifier: MIT */
/* Pure-C state machine backing the BK7258 RTC init mutex leak guard.
 *
 * Tracks exact (slot, handle) pairs created during the owning task's RTC init
 * scope so an un-destroyed static mutex overwritten on repeated init cycles
 * (leaking 128 B internal SRAM + 1/512 SMP spinlock slot per cycle) is safely
 * reused, while properly destroyed mutexes, unrelated tasks, dirty pointers,
 * and future fixed SDK builds pass through with zero side effects.
 */
#ifndef XIAOTAI_BK_RTC_MUTEX_GUARD_CORE_H
#define XIAOTAI_BK_RTC_MUTEX_GUARD_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BK_RTC_MUTEX_GUARD_SLOTS 16U

typedef struct {
    void *slot;   /* Address of caller's mutex handle storage (beken_mutex_t *). */
    void *handle; /* Opaque non-NULL mutex handle created by the underlying RTOS. */
} bk_rtc_mutex_guard_entry_t;

typedef struct {
    void *owner_task;
    uint32_t depth;
    uint32_t active_count;
    bk_rtc_mutex_guard_entry_t entries[BK_RTC_MUTEX_GUARD_SLOTS];
    uint32_t reuse_hits;
    uint32_t tracked_inserts;
    uint32_t tracked_clears;
    uint32_t table_overflows;
} bk_rtc_mutex_guard_t;

/* Resets all guard state and diagnostic counters. */
void bk_rtc_mutex_guard_init(bk_rtc_mutex_guard_t *g);

/* Enters the RTC init guard scope for `task`. Returns true only when `task`
 * now owns the active scope (caller must pair with bk_rtc_mutex_guard_leave).
 * Rejects NULL tasks (e.g. pre-scheduler boot or ISR) and foreign concurrent
 * tasks without disturbing an active owner. */
bool bk_rtc_mutex_guard_enter(bk_rtc_mutex_guard_t *g, void *task);

/* Leaves one nesting level of the RTC init guard scope owned by `task`. */
void bk_rtc_mutex_guard_leave(bk_rtc_mutex_guard_t *g, void *task);

/* Returns true iff `task` is non-NULL and currently owns the active scope. */
bool bk_rtc_mutex_guard_in_scope(const bk_rtc_mutex_guard_t *g, void *task);

/* Returns true iff `task` owns the active scope AND `(slot, current_handle)`
 * exactly matches an active tracked entry with `current_handle != NULL`. */
bool bk_rtc_mutex_guard_try_reuse(bk_rtc_mutex_guard_t *g, void *task,
                                  void *slot, void *current_handle);

/* Records `(slot, new_handle)` for an active scope owned by `task`. Updates an
 * existing `slot` in place to prevent duplicates. Returns false on invalid
 * arguments, out-of-scope calls, or table overflow (safe degradation). */
bool bk_rtc_mutex_guard_record(bk_rtc_mutex_guard_t *g, void *task,
                               void *slot, void *new_handle);

/* Clears the tracked entry matching `(slot, current_handle)` before the
 * underlying mutex destroy runs. Returns true if an entry was cleared. */
bool bk_rtc_mutex_guard_untrack(bk_rtc_mutex_guard_t *g, void *slot,
                                void *current_handle);

#ifdef __cplusplus
}
#endif

#endif /* XIAOTAI_BK_RTC_MUTEX_GUARD_CORE_H */
