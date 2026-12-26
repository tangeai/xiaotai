// SPDX-License-Identifier: MIT
#include "xiaotai/task_scope.h"
#include "internal.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/mem.h"

struct xiaotai_task_scope {
    xiaotai_task_fn_t entry;
    void *arg;
    void *storage;
    xiaotai_signal_t returned;
    atomic_bool done;
    xiaotai_task_scope_t **owner_slot;
    xiaotai_task_scope_t *next;
    bool signaled; /* accessed only by the serialized waiter */
};

/* Owner-launched scopes have a module-lifetime slot. Only the framework
 * owner touches this list until teardown takes over after owner exit. */
static xiaotai_task_scope_t *owner_scopes;

static void run(void *opaque)
{
    xiaotai_task_scope_t *s = opaque;
    s->entry(s->arg);
    xiaotai_signal_give(&s->returned);
    /* A wake can preempt signal_give. Only this store releases the signal
     * itself, the payload and the scope. Never dereference them again. */
    atomic_store_explicit(&s->done, true, memory_order_release);
    xiaotai_task_exit();
}

xiaotai_err_t xiaotai_scope_start(xiaotai_task_scope_t **slot, const xiaotai_task_config_t *config)
{
    if (!slot || !config || !config->entry || !config->name) return XIAOTAI_ERR_INVALID_ARG;
    if (*slot) return XIAOTAI_ERR_INVALID_STATE;
    /* Some ports only guarantee four-byte heap alignment. Preserve their
     * existing allocator ABI and return the exact pointer we received. */
    const size_t align = _Alignof(xiaotai_task_scope_t);
    unsigned char *storage = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1,
                                                sizeof(xiaotai_task_scope_t) + align - 1);
    if (!storage) return XIAOTAI_ERR_NO_MEM;
    const size_t padding = (align - (uintptr_t)storage % align) % align;
    xiaotai_task_scope_t *s = (xiaotai_task_scope_t *)(void *)(storage + padding);
    s->storage = storage;
    atomic_init(&s->done, false);
    s->signaled = false;
    s->entry = config->entry;
    s->arg = config->arg;
    xiaotai_err_t rc = xiaotai_signal_init(&s->returned);
    if (!rc) {
        xiaotai_task_t task;
        xiaotai_task_config_t wrapped = *config;
        wrapped.entry = run;
        wrapped.arg = s;
        rc = xiaotai_task_create(&wrapped, &task);
        if (!rc) {
            if (xiaotai_on_owner()) {
                s->owner_slot = slot;
                s->next = owner_scopes;
                owner_scopes = s;
            }
            *slot = s;
            return XIAOTAI_OK;
        }
        xiaotai_signal_deinit(&s->returned);
    }
    xiaotai_mem_free(s->storage);
    return rc;
}

xiaotai_err_t xiaotai_scope_wait(xiaotai_task_scope_t **slot, uint32_t timeout_ms)
{
    if (!slot || timeout_ms == XIAOTAI_WAIT_FOREVER) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_task_scope_t *s = *slot;
    if (!s) return XIAOTAI_OK;
    if (!atomic_load_explicit(&s->done, memory_order_acquire)) {
        if (!timeout_ms) return XIAOTAI_ERR_TIMEOUT;
        const int64_t start = xiaotai_time_us();
        /* A binary notification is sent only once. A retry after the take
         * but before the store must wait on done, never on a second give. */
        if (!s->signaled) s->signaled = xiaotai_signal_take(&s->returned, timeout_ms);
        while (!atomic_load_explicit(&s->done, memory_order_acquire)) {
            if (!s->signaled || xiaotai_time_us() - start >= (int64_t)timeout_ms * 1000)
                return XIAOTAI_ERR_TIMEOUT;
            xiaotai_delay_ms(1);
        }
    }
    if (s->owner_slot) {
        xiaotai_task_scope_t **cursor = &owner_scopes;
        while (*cursor != s) cursor = &(*cursor)->next;
        *cursor = s->next;
    }
    xiaotai_signal_deinit(&s->returned);
    xiaotai_mem_free(s->storage);
    *slot = NULL;
    return XIAOTAI_OK;
}

void fw_scopes_reset(void)
{
    while (owner_scopes) {
        /* A timed-out wait retains the slot. Do not free its payload early. */
        (void)xiaotai_scope_wait(owner_scopes->owner_slot, 100);
    }
}
