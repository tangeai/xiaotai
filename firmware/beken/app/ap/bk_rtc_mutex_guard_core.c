/* SPDX-License-Identifier: MIT */
/* Pure-C state machine implementation for BK7258 RTC init mutex leak guard. */

#include "bk_rtc_mutex_guard_core.h"

#include <string.h>

void bk_rtc_mutex_guard_init(bk_rtc_mutex_guard_t *g)
{
    if (!g) {
        return;
    }
    memset(g, 0, sizeof(*g));
}

bool bk_rtc_mutex_guard_enter(bk_rtc_mutex_guard_t *g, void *task)
{
    if (!g || !task) {
        return false;
    }
    if (g->depth == 0U) {
        g->owner_task = task;
        g->depth = 1U;
        return true;
    }
    if (g->owner_task != task || g->depth == UINT32_MAX) {
        return false;
    }
    ++g->depth;
    return true;
}

void bk_rtc_mutex_guard_leave(bk_rtc_mutex_guard_t *g, void *task)
{
    if (!g || !task || g->depth == 0U || g->owner_task != task) {
        return;
    }
    --g->depth;
    if (g->depth == 0U) {
        g->owner_task = NULL;
    }
}

bool bk_rtc_mutex_guard_in_scope(const bk_rtc_mutex_guard_t *g, void *task)
{
    return g != NULL && task != NULL && g->depth > 0U && g->owner_task == task;
}

bool bk_rtc_mutex_guard_try_reuse(bk_rtc_mutex_guard_t *g, void *task,
                                  void *slot, void *current_handle)
{
    if (!bk_rtc_mutex_guard_in_scope(g, task) || !slot || !current_handle ||
        g->active_count == 0U) {
        return false;
    }
    for (size_t i = 0U; i < BK_RTC_MUTEX_GUARD_SLOTS; ++i) {
        if (g->entries[i].slot == slot && g->entries[i].handle == current_handle) {
            ++g->reuse_hits;
            return true;
        }
    }
    return false;
}

bool bk_rtc_mutex_guard_record(bk_rtc_mutex_guard_t *g, void *task,
                               void *slot, void *new_handle)
{
    if (!bk_rtc_mutex_guard_in_scope(g, task) || !slot || !new_handle) {
        return false;
    }

    size_t free_idx = BK_RTC_MUTEX_GUARD_SLOTS;
    for (size_t i = 0U; i < BK_RTC_MUTEX_GUARD_SLOTS; ++i) {
        if (g->entries[i].slot == slot) {
            g->entries[i].handle = new_handle;
            return true;
        }
        if (g->entries[i].slot == NULL && free_idx == BK_RTC_MUTEX_GUARD_SLOTS) {
            free_idx = i;
        }
    }

    if (free_idx == BK_RTC_MUTEX_GUARD_SLOTS) {
        ++g->table_overflows;
        return false;
    }

    g->entries[free_idx].slot = slot;
    g->entries[free_idx].handle = new_handle;
    ++g->active_count;
    ++g->tracked_inserts;
    return true;
}

bool bk_rtc_mutex_guard_untrack(bk_rtc_mutex_guard_t *g, void *slot,
                                void *current_handle)
{
    if (!g || !slot || !current_handle || g->active_count == 0U) {
        return false;
    }
    for (size_t i = 0U; i < BK_RTC_MUTEX_GUARD_SLOTS; ++i) {
        if (g->entries[i].slot == slot && g->entries[i].handle == current_handle) {
            g->entries[i].slot = NULL;
            g->entries[i].handle = NULL;
            --g->active_count;
            ++g->tracked_clears;
            return true;
        }
    }
    return false;
}
