// SPDX-License-Identifier: MIT
/* Deterministic scheduler. Run the child (and the reaper) even before
 * OSTaskCreate returns, and recycle the very same stack and TCB addresses. */
#include "mock_task.h"
#include "xiaotai/port/os.h"

#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

enum { WORKERS = 12, PAGE = 128 };
static struct {
    _Alignas(8) unsigned char record[512];
    _Alignas(PAGE) unsigned char stack[4096];
    bool record_used, stack_used;
} pool[WORKERS];
typedef struct { OS_TCB *tcb; void (*run)(void *); void *arg; } native_t;
static native_t tasks[WORKERS + 1];
static OS_TCB caller;
void *OSTCBCur[2] = {NULL, &caller};
volatile unsigned char OSRunning = 3; /* Both CPUs still starting. */
static bool irq, critical, locked, pending, ready, fail_signal, fail_priority, immediate;
static unsigned fail_alloc, fail_create, fail_delete, deletes, calls, blocks;
static bool changed_owner;
static unsigned retries;
static jmp_buf *switch_to;
static xiaotai_task_t ids[WORKERS], stale;
static xiaotai_mem_kind_t requested;
static unsigned expected_size;

int is_cpu_int_nesting(void) { return irq; }
void spin_lock(unsigned *lock) { assert(!locked && !*lock); *lock = 1; locked = true; }
void spin_unlock(unsigned *lock) { assert(locked && *lock); *lock = 0; locked = false; }
void uCOS_ENTER_CRITICAL(void) { assert(!critical && !locked); critical = true; }
void uCOS_EXIT_CRITICAL(void) { assert(critical); critical = false; }

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t n, size_t size)
{
    assert(kind == XIAOTAI_MEM_INTERNAL && !locked && !critical && n == 1);
    assert(size <= sizeof(pool[0].record));
    if (fail_alloc && !--fail_alloc) return NULL;
    for (int i = 0; i < WORKERS; ++i) if (!pool[i].record_used) {
        pool[i].record_used = true;
        ++blocks;
        return memset(pool[i].record, 0, size);
    }
    return NULL;
}

void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t align, size_t size)
{
    assert(kind == requested && !locked && !critical);
    assert(align == PAGE && size == expected_size && size <= sizeof(pool[0].stack));
    if (fail_alloc && !--fail_alloc) return NULL;
    for (int i = 0; i < WORKERS; ++i) if (!pool[i].stack_used) {
        pool[i].stack_used = true;
        ++blocks;
        return pool[i].stack;
    }
    return NULL;
}

void xiaotai_mem_free(void *p)
{
    if (!p) return;
    assert(!locked && !critical && blocks);
    for (int i = 0; i <= WORKERS; ++i) {
        OS_TCB *t = tasks[i].tcb;
        assert(!t || (p != t && p != t->p_stk_base));
    }
    for (int i = 0; i < WORKERS; ++i) {
        if (pool[i].record == p) {
            assert(pool[i].record_used && !pool[i].stack_used);
            pool[i].record_used = false;
        } else if (pool[i].stack == p) {
            assert(pool[i].stack_used);
            pool[i].stack_used = false;
        } else continue;
        --blocks;
        return;
    }
    assert(0);
}

bool xiaotai_mem_is_external(const void *p) { (void)p; return false; }
xiaotai_err_t xiaotai_signal_init(xiaotai_signal_t *s)
{
    assert(s && !locked && !ready);
    if (fail_signal) return XIAOTAI_ERR_NO_MEM;
    ready = true;
    return XIAOTAI_OK;
}
void xiaotai_signal_deinit(xiaotai_signal_t *s) { assert(s && ready && !locked); ready = false; }
void xiaotai_signal_give(xiaotai_signal_t *s) { assert(s && ready && !locked); pending = true; }
bool xiaotai_signal_take(xiaotai_signal_t *s, uint32_t timeout)
{
    assert(!OSRunning && s && ready && !locked && timeout == XIAOTAI_WAIT_FOREVER);
    if (!pending) longjmp(*switch_to, 1);
    pending = false;
    return true;
}

static void dispatch(int i)
{
    jmp_buf here;
    jmp_buf *saved = switch_to;
    void *prev = OSTCBCur[1];
    switch_to = &here;
    assert(tasks[i].tcb);
    OSTCBCur[1] = tasks[i].tcb;
    if (!setjmp(here)) {
        tasks[i].run(tasks[i].arg);
        assert(0);
    }
    OSTCBCur[1] = prev;
    switch_to = saved;
}

void os_time_dly(int ticks)
{
    assert(!locked && !critical && ticks > 0);
    if (OSTCBCur[1] != tasks[0].tcb) longjmp(*switch_to, 1);
    assert(blocks && ++retries <= 2);
}

unsigned char OSTaskCreate(void (*fn)(void *), OS_TCB *t, void *arg, OS_STK *top,
                           unsigned char priority, void **queue, uint16_t size,
                           unsigned char slice, char *name)
{
    assert(!locked && !critical && !queue && !size && slice && *name);
    assert(t->fork_thread == 1 && t->OSCoreAffinity < 2);
    assert(!((uintptr_t)t->p_stk_base % PAGE) && t->stk_size >= 256);
    assert(top == t->p_stk_base + t->stk_size - 1);
    if (fail_create && !--fail_create) return 25;
    int i = 0;
    while (i <= WORKERS && tasks[i].tcb) {
        assert(strcmp(tasks[i].tcb->name, name));
        ++i;
    }
    assert(i <= WORKERS);
    if (i) {
        assert(t->stk_size * sizeof(OS_STK) == expected_size);
        assert((void *)t == pool[i - 1].record && (void *)t->p_stk_base == pool[i - 1].stack);
    }
    t->OSTCBPrio = priority;
    t->name = name;
    tasks[i] = (native_t){t, fn, arg};
    if (i && immediate) {
        dispatch(i);
        /* A coalesced wake for a different exit may reach the reaper
         * while this child is already parked but create has not returned. */
        pending = true;
        dispatch(0);
        assert(tasks[i].tcb == t && blocks == 2);
    }
    return 0;
}

unsigned char OSTaskChangePrio(char *name, unsigned char priority)
{
    assert(name == OS_TASK_SELF && !locked && !critical);
    if (fail_priority) return 14;
    ((OS_TCB *)OSTCBCur[1])->OSTCBPrio = priority;
    return 0;
}

void *os_task_get_handle(const char *name)
{
    if (name == OS_TASK_SELF) return OSTCBCur[1];
    assert(critical);
    if (changed_owner) {
        changed_owner = false;
        return &caller;
    }
    for (int i = 0; i <= WORKERS; ++i)
        if (tasks[i].tcb && !strcmp(tasks[i].tcb->name, name)) return tasks[i].tcb;
    return NULL;
}

int os_task_del_res(const char *name)
{
    assert(name == OS_TASK_SELF && OSTCBCur[1] == &caller);
    longjmp(*switch_to, 1);
}

int os_task_del(const char *name)
{
    assert(!critical && !locked && OSTCBCur[1] == tasks[0].tcb);
    if (fail_delete && !--fail_delete) return 31;
    for (int i = 1; i <= WORKERS; ++i) {
        OS_TCB *t = tasks[i].tcb;
        if (!t || strcmp(t->name, name)) continue;
        assert(t->fork_thread && blocks >= 2);
        ++deletes;
        tasks[i].tcb = NULL;
        return 0;
    }
    assert(0);
    return 14;
}

static void worker(void *arg)
{
    xiaotai_task_t borrowed;
    assert(xiaotai_task_is_current(arg) && !xiaotai_task_is_current(&stale));
    assert(xiaotai_task_borrow_current(&borrowed) == XIAOTAI_OK);
    assert(xiaotai_task_is_current(&borrowed));
    assert(xiaotai_require_internal_stack("test") == XIAOTAI_OK);
    assert(!xiaotai_task_current_stack_free());
    ++calls;
    if (calls % 2) xiaotai_task_exit();
}

int main(void)
{
    xiaotai_task_config_t c = {.name = "shared", .entry = worker, .arg = ids,
        .stack_bytes = 1025, .stack = XIAOTAI_MEM_BULK, .priority = 5, .core = 1};
    expected_size = 1152;
    requested = c.stack;
    assert(xiaotai_task_create(&c, ids) == XIAOTAI_ERR_INVALID_STATE);
    OSRunning = 1;
    assert(xiaotai_task_create(&c, ids) == XIAOTAI_ERR_INVALID_STATE);
    OSRunning = 2;
    assert(xiaotai_task_create(&c, ids) == XIAOTAI_ERR_INVALID_STATE);
    OSRunning = 0;
    OSTCBCur[1] = NULL;
    assert(xiaotai_task_borrow_current(ids) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_task_create(&c, ids) == XIAOTAI_ERR_INVALID_STATE);
    OSTCBCur[1] = &caller;
    irq = true;
    assert(xiaotai_task_borrow_current(ids) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_task_create(&c, ids) == XIAOTAI_ERR_INVALID_STATE);
    irq = false;
    assert(xiaotai_task_borrow_current(ids) == XIAOTAI_OK && xiaotai_task_is_current(ids));
    jmp_buf native_exit;
    switch_to = &native_exit;
    if (!setjmp(native_exit)) xiaotai_task_exit();
    assert(!ready && !blocks);
    caller.OSTCBPrio = 7;
    unsigned old = 9;
    fail_priority = true;
    assert(xiaotai_task_set_current_priority(3, &old) != XIAOTAI_OK && old == 9);
    fail_priority = false;
    assert(xiaotai_task_set_current_priority(3, &old) == XIAOTAI_OK && old == 7);
    assert(xiaotai_task_set_current_priority(32, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_task_create(NULL, ids) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_task_create(&c, NULL) == XIAOTAI_ERR_INVALID_ARG);
    c.stack_bytes = UINT32_MAX;
    assert(xiaotai_task_create(&c, ids) != XIAOTAI_OK);
    c.stack_bytes = 1025;
    c.stack = XIAOTAI_MEM_DMA;
    assert(xiaotai_task_create(&c, ids) == XIAOTAI_ERR_INVALID_ARG);
    c.stack = requested;
    c.core = 2;
    assert(xiaotai_task_create(&c, ids) == XIAOTAI_ERR_INVALID_ARG);
    c.core = 1;
    assert(!ready && !blocks);
    fail_signal = true;
    assert(xiaotai_task_create(&c, ids) != XIAOTAI_OK && !ready && !blocks);
    fail_signal = false;
    fail_create = 1;
    assert(xiaotai_task_create(&c, ids) != XIAOTAI_OK && !ready && !blocks);
    for (int i = 1; i <= 2; ++i) {
        fail_alloc = i;
        assert(xiaotai_task_create(&c, ids) == XIAOTAI_ERR_NO_MEM);
        assert(!blocks && !xiaotai_task_is_current(ids));
    }
    fail_create = 1;
    assert(xiaotai_task_create(&c, ids) != XIAOTAI_OK && !blocks && !tasks[1].tcb);

    for (unsigned i = 0; i < 128; ++i) {
        immediate = (i & 2) != 0;
        c.core = (i & 1) ? XIAOTAI_CORE_ANY : 1;
        requested = c.stack = (i & 1) ? XIAOTAI_MEM_INTERNAL : XIAOTAI_MEM_BULK;
        assert(xiaotai_task_create(&c, ids) == XIAOTAI_OK);
        assert(tasks[1].tcb->OSCoreAffinity == (c.core == 1));
        assert(tasks[1].tcb->OSTCBPrio == 5);
        if (!immediate) dispatch(1);
        assert(blocks == 2);
        stale = ids[0];
        if (!i) fail_delete = 1;
        if (i == 1) changed_owner = true;
        dispatch(0);
        assert(!blocks && deletes == i + 1 && !pending);
    }
    assert(retries == 2 && !changed_owner);
    immediate = false;
    c.core = 0;
    c.stack_bytes = 1;
    expected_size = 1024;
    for (int i = 0; i < WORKERS; ++i) {
        c.arg = &ids[i];
        assert(xiaotai_task_create(&c, &ids[i]) == XIAOTAI_OK);
    }
    for (int i = WORKERS; i > 0; --i) dispatch(i);
    assert(blocks == 2 * WORKERS);
    dispatch(0);
    assert(!blocks && calls == 128 + WORKERS && deletes == calls && !locked && !critical);
    puts("BR28 native task ownership, exit, rollback and reuse passed");
}
