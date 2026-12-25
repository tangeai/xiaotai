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
static bool irq, critical, locked, fail_signal, fail_priority, immediate;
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

static void *alloc_record(xiaotai_mem_kind_t kind, size_t align, size_t size)
{
    assert(kind == XIAOTAI_MEM_INTERNAL && !locked && !critical && align == XIAOTAI_OS_ALIGN);
    assert(size <= sizeof(pool[0].record));
    if (fail_alloc && !--fail_alloc) return NULL;
    for (int i = 0; i < WORKERS; ++i) if (!pool[i].record_used) {
        pool[i].record_used = true;
        ++blocks;
        return memset(pool[i].record, 0xa5, size);
    }
    return NULL;
}

void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t align, size_t size)
{
    if (align != PAGE) return alloc_record(kind, align, size);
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
/* Keep the reaper and each task's binary notification independent. */
static xiaotai_signal_t *reaper, *last_init;
static unsigned ready, gives;
static uint32_t expected_timeout;
static void (*on_give)(void);
static xiaotai_task_t *on_take;

xiaotai_err_t xiaotai_signal_init(xiaotai_signal_t *s)
{
    assert(s && !locked && !critical);
    if (fail_signal) return XIAOTAI_ERR_NO_MEM;
    s->opaque[0] = 1; /* alive */
    s->opaque[1] = 0; /* pending */
    ++ready;
    last_init = s;
    return XIAOTAI_OK;
}

void xiaotai_signal_deinit(xiaotai_signal_t *s)
{
    assert(s && s->opaque[0] && ready && !locked && !critical);
    s->opaque[0] = 0;
    --ready;
}

void xiaotai_signal_give(xiaotai_signal_t *s)
{
    assert(s && s->opaque[0] && !locked && !critical);
    s->opaque[1] = 1;
    if (s == reaper) return;
    ++gives;
    if (on_give) {
        void (*fn)(void) = on_give;
        on_give = NULL;
        fn();
        assert(s->opaque[0]); /* The sender may still be inside OSSemPost. */
    }
}

bool xiaotai_signal_take(xiaotai_signal_t *s, uint32_t timeout)
{
    assert(!OSRunning && s && s->opaque[0] && !locked && !critical && !irq);
    if (s == reaper) {
        assert(timeout == XIAOTAI_WAIT_FOREVER);
        if (!s->opaque[1]) longjmp(*switch_to, 1);
    } else {
        assert(timeout == expected_timeout);
        if (on_take) {
            assert(timeout && !s->opaque[1]);
            xiaotai_task_t *target = on_take;
            on_take = NULL;
            xiaotai_task_notify(target);
        }
        if (!s->opaque[1]) {
            assert(timeout != XIAOTAI_WAIT_FOREVER);
            return false;
        }
    }
    s->opaque[1] = 0;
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

static uint32_t delayed;
void xiaotai_delay_ms(uint32_t ms) { assert(!locked && ms); delayed = ms; }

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
    if (fail_create && !--fail_create) {
        unsigned before = gives;
        xiaotai_task_notify(ids);
        assert(before == gives);
        return 25;
    }
    int i = 0;
    while (i <= WORKERS && tasks[i].tcb) {
        assert(strcmp(tasks[i].tcb->name, name));
        ++i;
    }
    assert(i <= WORKERS);
    if (!i) reaper = last_init;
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
        xiaotai_signal_give(reaper);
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
    assert(name == OS_TASK_SELF && OSTCBCur[1]);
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
    xiaotai_task_notify(&stale);
    assert(!xiaotai_task_wait_notify(0));
    xiaotai_task_notify(arg);
    xiaotai_task_notify(&borrowed);
    assert(xiaotai_task_wait_notify(0) && !xiaotai_task_wait_notify(0));
    expected_timeout = 17;
    assert(!xiaotai_task_wait_notify(17));
    on_take = &borrowed;
    assert(xiaotai_task_wait_notify(17) && !on_take);
    on_take = arg;
    expected_timeout = XIAOTAI_WAIT_FOREVER;
    assert(xiaotai_task_wait_notify(XIAOTAI_WAIT_FOREVER) && !on_take);
    expected_timeout = 0;
    ++calls;
    if (calls % 2) xiaotai_task_exit();
}

static void native_slots(void)
{
    OS_TCB sdk[5] = {0};
    xiaotai_task_t copy[4];
    for (unsigned i = 0; i < 4; ++i) {
        OSTCBCur[1] = &sdk[i];
        assert(xiaotai_task_borrow_current(&copy[i]) == XIAOTAI_OK);
    }
    OSTCBCur[1] = &sdk[4];
    assert(xiaotai_task_borrow_current(ids) == XIAOTAI_ERR_NO_MEM);
    xiaotai_task_notify(&copy[3]);
    for (volatile unsigned i = 0; i < 4; ++i) {
        OSTCBCur[1] = &sdk[i];
        assert(xiaotai_task_wait_notify(0) == (i == 3));
        jmp_buf here;
        switch_to = &here;
        if (!setjmp(here)) xiaotai_task_exit();
    }
    switch_to = NULL;
    OSTCBCur[1] = &caller;
    assert(!ready && !blocks);
}

static void receive(void *arg)
{
    assert(xiaotai_task_is_current(arg));
    assert(xiaotai_task_wait_notify(0) && !xiaotai_task_wait_notify(0));
}

static void during_post(void)
{
    xiaotai_task_notify(ids); /* Another sender finishes first. */
    dispatch(1);
    unsigned before = gives;
    xiaotai_task_notify(ids); /* Already exited, still on the list. */
    assert(gives == before);
    xiaotai_signal_give(reaper); /* Unrelated exit. */
    dispatch(0);
    assert(tasks[1].tcb && blocks == 2);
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
    assert(!xiaotai_task_wait_notify(0) && !delayed);
    assert(!xiaotai_task_wait_notify(19) && delayed == 19);
    fail_signal = true;
    assert(xiaotai_task_borrow_current(ids) != XIAOTAI_OK);
    fail_signal = false;
    assert(xiaotai_task_borrow_current(ids) == XIAOTAI_OK && xiaotai_task_is_current(ids));
    jmp_buf native_exit;
    switch_to = &native_exit;
    if (!setjmp(native_exit)) xiaotai_task_exit();
    assert(!ready && !blocks);
    xiaotai_task_t old_caller = ids[0], again;
    assert(xiaotai_task_borrow_current(ids) == XIAOTAI_OK);
    assert(xiaotai_task_borrow_current(&again) == XIAOTAI_OK);
    assert(!xiaotai_task_is_current(&old_caller));
    xiaotai_task_notify(&old_caller);
    assert(!xiaotai_task_wait_notify(0));
    xiaotai_task_notify(&again);
    assert(xiaotai_task_wait_notify(0));
    if (!setjmp(native_exit)) xiaotai_task_exit();
    switch_to = NULL;
    assert(!ready && !blocks);
    native_slots();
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

    fail_signal = true;
    assert(xiaotai_task_create(&c, ids) != XIAOTAI_OK && !blocks && ready == 1);
    fail_signal = false;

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
        assert(!blocks && deletes == i + 1 && ready == 1 && !reaper->opaque[1]);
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
    c.entry = receive;
    c.arg = ids;
    assert(xiaotai_task_create(&c, ids) == XIAOTAI_OK);
    unsigned before = gives;
    irq = true;
    xiaotai_task_notify(ids);
    assert(!xiaotai_task_wait_notify(0));
    irq = false;
    xiaotai_task_notify(NULL);
    xiaotai_task_notify(&(xiaotai_task_t){0});
    xiaotai_task_notify(&stale);
    assert(gives == before);
    on_give = during_post;
    xiaotai_task_notify(ids);
    assert(!on_give);
    dispatch(0);
    assert(!blocks && ready == 1 && deletes == calls + 1);
    xiaotai_task_notify(ids);
    assert(gives == before + 2);
    puts("BR28 task lifetime, notification, exit during post and reuse passed");
}
