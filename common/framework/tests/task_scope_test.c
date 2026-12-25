// SPDX-License-Identifier: MIT
#include "xiaotai/task_scope.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

#include "xiaotai/port/atomic.h"
#include "xiaotai/port/mem.h"

static xiaotai_signal_t release_worker, notified;
static atomic_bool hold_return;
static unsigned takes;
static bool resume_on_delay;
enum fault { NONE, HEAP, INIT, CREATE };
static enum fault fault;
static unsigned inits, deinits;

void __real_xiaotai_signal_give(xiaotai_signal_t *signal);
bool __real_xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms);
void __real_xiaotai_delay_ms(uint32_t ms);
xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *, xiaotai_task_t *);
xiaotai_err_t __real_xiaotai_signal_init(xiaotai_signal_t *);
void __real_xiaotai_signal_deinit(xiaotai_signal_t *);
void *__real_xiaotai_mem_calloc(xiaotai_mem_kind_t, size_t, size_t);
void __real_xiaotai_mem_free(void *);

void __wrap_xiaotai_signal_give(xiaotai_signal_t *signal)
{
    const bool pause = atomic_load(&hold_return);
    __real_xiaotai_signal_give(signal);
    /* Reproduce preemption between waking the owner and releasing the
     * signal object. Do not let the worker return until the second wait. */
    if (pause) {
        __real_xiaotai_signal_give(&notified);
        assert(__real_xiaotai_signal_take(&release_worker, 5000));
    }
}

bool __wrap_xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms)
{
    if (atomic_load(&hold_return)) {
        ++takes;
        assert(takes == 1); /* the only notification cannot be consumed twice */
    }
    return __real_xiaotai_signal_take(signal, ms);
}

void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    if (resume_on_delay) {
        resume_on_delay = false;
        __real_xiaotai_signal_give(&release_worker);
    }
    __real_xiaotai_delay_ms(ms);
}

/* Exercise a port whose heap only aligns to four bytes, on a startup
 * failure before any worker exists. */
static _Thread_local unsigned char *shifted;
static _Thread_local void *original;

void *__wrap_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (fault == HEAP) return NULL;
    if (fault != CREATE) return __real_xiaotai_mem_calloc(kind, count, size);
    assert(kind == XIAOTAI_MEM_INTERNAL && count == 1 && !original);
    original = __real_xiaotai_mem_calloc(kind, 1, size + XIAOTAI_OS_ALIGN);
    assert(original);
    shifted = (unsigned char *)original + ((uintptr_t)original % XIAOTAI_OS_ALIGN ? 0 : 4);
    assert((uintptr_t)shifted % XIAOTAI_OS_ALIGN != 0);
    return shifted;
}

void __wrap_xiaotai_mem_free(void *p)
{
    if (p && p == shifted) {
        p = original;
        original = shifted = NULL;
    }
    __real_xiaotai_mem_free(p);
}

xiaotai_err_t __wrap_xiaotai_signal_init(xiaotai_signal_t *signal)
{
    assert((uintptr_t)signal % XIAOTAI_OS_ALIGN == 0);
    if (fault == INIT) return XIAOTAI_ERR_NO_MEM;
    ++inits;
    return __real_xiaotai_signal_init(signal);
}

void __wrap_xiaotai_signal_deinit(xiaotai_signal_t *signal)
{
    ++deinits;
    __real_xiaotai_signal_deinit(signal);
}

xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *cfg, xiaotai_task_t *out)
{
    if (fault == CREATE) return XIAOTAI_FAIL;
    return __real_xiaotai_task_create(cfg, out);
}

static void put_value(void *arg)
{
    *(int *)arg = 73;
}

static void retry_after_wakeup(xiaotai_task_config_t cfg)
{
    xiaotai_task_scope_t *scope = NULL;
    int *value = xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, sizeof(*value));
    assert(value && !xiaotai_signal_init(&release_worker));
    assert(!xiaotai_signal_init(&notified));
    *value = 0;
    cfg.entry = put_value;
    cfg.arg = value;
    atomic_store(&hold_return, true);
    assert(!xiaotai_scope_start(&scope, &cfg));
    /* Allow a descheduled worker to reach the give before arming the
     * first wait. No timing guess about the scheduler or CPU count. */
    assert(__real_xiaotai_signal_take(&notified, 5000));
    assert(xiaotai_scope_wait(&scope, 2) == XIAOTAI_ERR_TIMEOUT && scope && takes == 1);
    assert(xiaotai_scope_wait(&scope, 0) == XIAOTAI_ERR_TIMEOUT && scope);
    resume_on_delay = true;
    assert(!xiaotai_scope_wait(&scope, 5000) && !scope && takes == 1);
    atomic_store(&hold_return, false);
    assert(!resume_on_delay && *value == 73);
    xiaotai_mem_free(value);
    xiaotai_signal_deinit(&notified);
    xiaotai_signal_deinit(&release_worker);

    int second = 0;
    cfg.arg = &second;
    assert(!xiaotai_scope_start(&scope, &cfg));
    for (unsigned i = 0; i < 5000 && scope; ++i) {
        xiaotai_err_t rc = xiaotai_scope_wait(&scope, 0);
        assert((rc == XIAOTAI_ERR_TIMEOUT && scope) || (rc == XIAOTAI_OK && !scope));
        if (scope) xiaotai_delay_ms(1);
    }
    assert(!scope && second == 73);
}

static void rollback(const xiaotai_task_config_t *cfg)
{
    xiaotai_task_scope_t *s = NULL;
    unsigned before = inits, returned = deinits;
    fault = HEAP;
    assert(xiaotai_scope_start(&s, cfg) == XIAOTAI_ERR_NO_MEM && !s && inits == before);
    fault = INIT;
    assert(xiaotai_scope_start(&s, cfg) == XIAOTAI_ERR_NO_MEM && !s && inits == before);
    fault = CREATE;
    assert(xiaotai_scope_start(&s, cfg) == XIAOTAI_FAIL && !s);
    assert(!original && !shifted && inits == before + 1 && deinits == returned + 1);
    fault = NONE;
}

static void work(void *arg)
{
    assert(xiaotai_signal_take(arg, 5000));
}

int main(void)
{
    xiaotai_task_scope_t *s = NULL;
    xiaotai_signal_t gate;
    assert(xiaotai_signal_init(&gate) == XIAOTAI_OK);
    const xiaotai_task_config_t cfg = {
        .name = "test_scope", .entry = work, .arg = &gate,
        .priority = 5, .core = XIAOTAI_CORE_ANY,
        .stack = XIAOTAI_MEM_INTERNAL, .stack_bytes = 256u * 1024u,
    };
    assert(xiaotai_scope_start(NULL, &cfg) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_scope_wait(NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_scope_start(&s, NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_task_config_t invalid = cfg;
    invalid.entry = NULL;
    assert(xiaotai_scope_start(&s, &invalid) == XIAOTAI_ERR_INVALID_ARG && !s);
    invalid = cfg;
    invalid.name = NULL;
    assert(xiaotai_scope_start(&s, &invalid) == XIAOTAI_ERR_INVALID_ARG && !s);
    assert(xiaotai_scope_wait(&s, 0) == XIAOTAI_OK);
    for (unsigned i = 0; i < 32; ++i) {
        assert(xiaotai_scope_start(&s, &cfg) == XIAOTAI_OK);
        assert(xiaotai_scope_start(&s, &cfg) == XIAOTAI_ERR_INVALID_STATE);
        assert(xiaotai_scope_wait(&s, XIAOTAI_WAIT_FOREVER) == XIAOTAI_ERR_INVALID_ARG);
        assert(xiaotai_scope_wait(&s, i ? 0 : 1) == XIAOTAI_ERR_TIMEOUT && s);
        xiaotai_signal_give(&gate);
        assert(xiaotai_scope_wait(&s, 5000) == XIAOTAI_OK && !s);
        assert(xiaotai_scope_wait(&s, 0) == XIAOTAI_OK);
    }
    retry_after_wakeup(cfg);
    rollback(&cfg);
    xiaotai_signal_deinit(&gate);
    assert(inits == deinits);
    puts("scopes: timed-out tasks retain their payload until completion");
    return 0;
}
