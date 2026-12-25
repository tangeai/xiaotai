// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"
#include <stdatomic.h>

/* One owner, one returning task. The owner requests cancellation via its
 * own protocol before waiting. A timeout leaves the entire scope and its
 * payload alive. No OS task ID is used after creation. The entry must
 * return normally and must not call task_exit itself. A successful wait
 * guarantees the last payload access, not reclamation of the OS stack.
 * Poll with wait(0) on the owner loop. Blocking waits are for workers or
 * shutdown only. Never wait for the current task. */
typedef struct {
    xiaotai_task_fn_t entry;
    void *arg;
    xiaotai_signal_t returned;
    atomic_bool done;
} xiaotai_task_scope_t;

static inline void xiaotai_scope_entry(void *opaque)
{
    xiaotai_task_scope_t *s = opaque;
    s->entry(s->arg);
    xiaotai_signal_give(&s->returned);
    /* A waiter can wake before signal_give releases the native object.
     * This release is the last access to the scope or its payload. */
    atomic_store_explicit(&s->done, true, memory_order_release);
    xiaotai_task_exit();
}

static inline xiaotai_err_t xiaotai_scope_start(xiaotai_task_scope_t **slot,
                                                const xiaotai_task_config_t *config)
{
    if (!slot || !config || !config->entry || !config->name) return XIAOTAI_ERR_INVALID_ARG;
    if (*slot) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_task_scope_t *s = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*s));
    if (!s) return XIAOTAI_ERR_NO_MEM;
    atomic_init(&s->done, false);
    s->entry = config->entry;
    s->arg = config->arg;
    xiaotai_err_t rc = xiaotai_signal_init(&s->returned);
    if (!rc) {
        xiaotai_task_t task;
        xiaotai_task_config_t wrapped = *config;
        wrapped.entry = xiaotai_scope_entry;
        wrapped.arg = s;
        rc = xiaotai_task_create(&wrapped, &task);
        if (!rc) {
            *slot = s;
            return XIAOTAI_OK;
        }
        xiaotai_signal_deinit(&s->returned);
    }
    xiaotai_mem_free(s);
    return rc;
}

static inline xiaotai_err_t xiaotai_scope_wait(xiaotai_task_scope_t **slot, uint32_t timeout_ms)
{
    if (!slot || timeout_ms == XIAOTAI_WAIT_FOREVER) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_task_scope_t *s = *slot;
    if (!s) return XIAOTAI_OK;
    const int64_t start = xiaotai_time_us();
    if (!atomic_load_explicit(&s->done, memory_order_acquire) && timeout_ms)
        (void)xiaotai_signal_take(&s->returned, timeout_ms);
    while (!atomic_load_explicit(&s->done, memory_order_acquire)) {
        if (xiaotai_time_us() - start >= (int64_t)timeout_ms * 1000) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
    }
    xiaotai_signal_deinit(&s->returned);
    xiaotai_mem_free(s);
    *slot = NULL;
    return XIAOTAI_OK;
}
