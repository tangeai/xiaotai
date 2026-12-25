// SPDX-License-Identifier: MIT
/* BR28 uC/OS task lifetime. Keep SDK types private to this translation unit. */
#ifdef XIAOTAI_BYLE_TASK_SDK_HEADER
#include XIAOTAI_BYLE_TASK_SDK_HEADER
#else
#include "os/os_api.h"
#include "system/spinlock.h"

/* Pin the layout used by OSTaskCreate and OS_TASK_DEL_HOOK in system.a. */
_Static_assert(sizeof(OS_TCB) == 96, "BR28 TCB");
_Static_assert(__builtin_offsetof(OS_TCB, fork_thread) == 61, "BR28 ownership");
_Static_assert(__builtin_offsetof(OS_TCB, stk_size) == 72, "BR28 stack words");
_Static_assert(__builtin_offsetof(OS_TCB, p_stk_base) == 76, "BR28 stack base");
#endif

#include "xiaotai/port/os.h"
#include <string.h>

enum { PAGE_BYTES = 128, MIN_STACK = 1024, REAPER_BYTES = 2048, SLICE = 10 };
_Static_assert(sizeof(OS_STK) == 4, "BR28 stack word");

typedef struct {
    uintptr_t address;
    uint32_t serial; /* Never issue zero or recycle a serial. */
} identity_t;
_Static_assert(sizeof(identity_t) <= sizeof(xiaotai_task_t), "task storage");
_Static_assert(_Alignof(identity_t) <= _Alignof(xiaotai_task_t), "task alignment");

typedef struct {
    xiaotai_signal_t signal;
    uint32_t serial;
    unsigned senders;
} notice_t;

/* Long-lived SDK callers can borrow their identity without a worker or
 * stack allocation. Only the owner borrows and retires its own slot. */
enum { NATIVE_CALLERS = 4 };
typedef struct {
    OS_TCB *owner;
    notice_t notice;
} native_caller_t;
static native_caller_t s_native[NATIVE_CALLERS];

typedef struct worker {
    OS_TCB tcb;
    notice_t notice;
    struct worker *next;
    xiaotai_task_fn_t entry;
    void *arg;
    bool entered, created, exited;
    char name[32];
} worker_t;

static DEFINE_SPINLOCK(s_lock);
static worker_t *s_workers;
static uint32_t s_serial;
static xiaotai_signal_t s_wake;

static OS_TCB *current(void)
{
    /* OSInit sets both startup bits. Each CPU clears its bit at OSStart. */
    if (OSRunning || is_cpu_int_nesting()) return NULL;
    return os_task_get_handle(OS_TASK_SELF);
}

/* Called with s_lock held. No kernel operations under the list lock. */
static worker_t *find_worker(OS_TCB *tcb)
{
    for (worker_t *w = s_workers; w; w = w->next)
        if (&w->tcb == tcb) return w;
    return NULL;
}

static native_caller_t *find_native(OS_TCB *tcb)
{
    for (unsigned i = 0; i < NATIVE_CALLERS; ++i)
        if (s_native[i].owner == tcb) return &s_native[i];
    return NULL;
}

static notice_t *notice_for(OS_TCB *tcb, worker_t **worker)
{
    *worker = find_worker(tcb);
    if (*worker) return (*worker)->exited ? NULL : &(*worker)->notice;
    native_caller_t *slot = find_native(tcb);
    return slot ? &slot->notice : NULL;
}

static void publish(xiaotai_task_t *out, OS_TCB *tcb, uint32_t serial)
{
    const identity_t id = {(uintptr_t)tcb, serial};
    memset(out, 0, sizeof(*out));
    memcpy(out, &id, sizeof(id));
}

xiaotai_err_t xiaotai_task_borrow_current(xiaotai_task_t *task)
{
    if (!task) return XIAOTAI_ERR_INVALID_ARG;
    OS_TCB *self = current();
    if (!self) return XIAOTAI_ERR_INVALID_STATE;
    spin_lock(&s_lock);
    worker_t *w;
    notice_t *n = notice_for(self, &w);
    if (n) {
        publish(task, self, n->serial);
        spin_unlock(&s_lock);
        return XIAOTAI_OK;
    }
    native_caller_t *slot = find_native(NULL);
    if (w || !slot || s_serial == UINT32_MAX) {
        spin_unlock(&s_lock);
        return !slot ? XIAOTAI_ERR_NO_MEM : XIAOTAI_ERR_INVALID_STATE;
    }
    slot->owner = self;
    uint32_t serial = ++s_serial;
    spin_unlock(&s_lock);
    xiaotai_err_t err = xiaotai_signal_init(&slot->notice.signal);
    spin_lock(&s_lock);
    if (err == XIAOTAI_OK) {
        slot->notice.serial = serial;
        publish(task, self, serial);
    } else slot->owner = NULL;
    spin_unlock(&s_lock);
    return err;
}

bool xiaotai_task_is_current(const xiaotai_task_t *task)
{
    OS_TCB *self = current();
    if (!task || !self) return false;
    identity_t id;
    memcpy(&id, task, sizeof(id));
    if (id.address != (uintptr_t)self) return false;
    spin_lock(&s_lock);
    worker_t *w;
    notice_t *n = notice_for(self, &w);
    bool same = n && id.serial && n->serial == id.serial;
    spin_unlock(&s_lock);
    return same;
}

static bool reclaimable(const worker_t *w)
{
    return w->created && w->exited && !w->notice.senders;
}

void xiaotai_task_notify(xiaotai_task_t *task)
{
    if (!task || !current()) return;
    identity_t id;
    memcpy(&id, task, sizeof(id));
    if (!id.address || !id.serial) return;

    /* Compare addresses only. Never follow a pointer from the handle.
     * OSSemPost may schedule the recipient through exit before returning. */
    spin_lock(&s_lock);
    worker_t *w;
    notice_t *n = notice_for((OS_TCB *)id.address, &w);
    /* Until entry or successful creation the creator may still roll back. */
    if (!n || n->serial != id.serial || (w && !w->created && !w->entered)) {
        spin_unlock(&s_lock);
        return;
    }
    ++n->senders;
    spin_unlock(&s_lock);
    xiaotai_signal_give(&n->signal);
    spin_lock(&s_lock);
    --n->senders;
    bool wake = w && reclaimable(w);
    spin_unlock(&s_lock);
    if (wake) xiaotai_signal_give(&s_wake);
}

bool xiaotai_task_wait_notify(uint32_t timeout_ms)
{
    OS_TCB *self = current();
    if (!self) return false;
    spin_lock(&s_lock);
    worker_t *w;
    notice_t *n = notice_for(self, &w);
    spin_unlock(&s_lock);
    /* Only the running owner can retire this object. */
    if (n) return xiaotai_signal_take(&n->signal, timeout_ms);
    /* An SDK caller that never borrowed has no published identity. */
    if (timeout_ms) {
        do xiaotai_delay_ms(timeout_ms);
        while (timeout_ms == XIAOTAI_WAIT_FOREVER);
    }
    return false;
}

static int start(OS_TCB *tcb, OS_STK *base, uint32_t bytes, unsigned priority,
                 int core, char *name, xiaotai_task_fn_t fn, void *arg)
{
    /* The SDK's os_task_create_static still allocates a VM stack and its
     * normal delete hook frees both objects. Use the kernel entry directly
     * with caller-owned storage. fork_thread suppresses BOTH hook frees. */
    tcb->fork_thread = 1;
    tcb->p_stk_base = base;
    tcb->stk_size = bytes / sizeof(OS_STK);
    tcb->OSCoreAffinity = core == XIAOTAI_CORE_ANY ? 0 : (uint8_t)core;
    return OSTaskCreate(fn, tcb, arg, base + tcb->stk_size - 1, (uint8_t)priority,
                        NULL, 0, SLICE, name);
}

static void release(worker_t *w)
{
    xiaotai_signal_deinit(&w->notice.signal);
    xiaotai_mem_free(w->tcb.p_stk_base);
    xiaotai_mem_free(w);
}

/* Only the platform reaper removes a successfully started worker. The
 * kernel may have run it to completion before OSTaskCreate returned. */
static void reap(void *unused)
{
    (void)unused;
    for (;;) {
        (void)xiaotai_signal_take(&s_wake, XIAOTAI_WAIT_FOREVER);
        worker_t *batch = NULL;
        spin_lock(&s_lock);
        worker_t **link = &s_workers;
        while (*link) {
            worker_t *w = *link;
            if (reclaimable(w)) {
                *link = w->next;
                w->next = batch;
                batch = w;
            } else link = &w->next;
        }
        spin_unlock(&s_lock);

        bool retry = false;
        while (batch) {
            worker_t *w = batch;
            batch = w->next;
            /* Never delete a replacement by name. Only this port may
             * delete its workers. OSTaskDel waits for both cores to stop
             * referencing the TCB as current or next-to-run. */
            uCOS_ENTER_CRITICAL();
            bool own = os_task_get_handle(w->name) == &w->tcb;
            uCOS_EXIT_CRITICAL();
            if (own && os_task_del(w->name) == OS_NO_ERR) {
                release(w);
            } else {
                spin_lock(&s_lock);
                w->next = s_workers;
                s_workers = w;
                spin_unlock(&s_lock);
                retry = true;
            }
        }
        if (retry) {
            os_time_dly(1);
            xiaotai_signal_give(&s_wake);
        }
    }
}

static xiaotai_err_t ensure_reaper(void)
{
    static OS_TCB tcb;
    static _Alignas(PAGE_BYTES) OS_STK stack[REAPER_BYTES / sizeof(OS_STK)];
    static char name[] = "xt_reap";
    static bool ready, starting;
    for (;;) {
        spin_lock(&s_lock);
        bool live = ready;
        bool create = !live && !starting;
        if (create) starting = true;
        spin_unlock(&s_lock);
        if (live) return XIAOTAI_OK;
        if (create) break;
        os_time_dly(1);
    }

    xiaotai_err_t err = xiaotai_signal_init(&s_wake);
    if (err == XIAOTAI_OK) {
        memset(&tcb, 0, sizeof(tcb));
        if (start(&tcb, stack, REAPER_BYTES, 5, 0, name, reap, NULL) != OS_NO_ERR) {
            xiaotai_signal_deinit(&s_wake);
            err = XIAOTAI_FAIL;
        }
    }
    spin_lock(&s_lock);
    ready = err == XIAOTAI_OK;
    starting = false;
    spin_unlock(&s_lock);
    return err;
}

void xiaotai_task_exit(void)
{
    OS_TCB *self = current();
    spin_lock(&s_lock);
    worker_t *w = find_worker(self);
    bool managed = w != NULL;
    if (managed) w->exited = true;
    bool wake = managed && reclaimable(w);
    native_caller_t *slot = !managed && self ? find_native(self) : NULL;
    if (slot) {
        slot->notice.serial = 0;
        while (slot->notice.senders) {
            spin_unlock(&s_lock);
            os_time_dly(1);
            spin_lock(&s_lock);
        }
        spin_unlock(&s_lock);
        xiaotai_signal_deinit(&slot->notice.signal);
        spin_lock(&s_lock);
        slot->owner = NULL;
    }
    spin_unlock(&s_lock);
    /* No access to the record after publication. Only a different task can
     * run OSTaskDel. A borrowed SDK task retains its native lifetime. */
    if (wake) xiaotai_signal_give(&s_wake);
    if (!managed && self) (void)os_task_del_res(OS_TASK_SELF);
    for (;;) os_time_dly(100);
}

static void run(void *arg)
{
    worker_t *w = arg;
    spin_lock(&s_lock);
    w->entered = true;
    spin_unlock(&s_lock);
    w->entry(w->arg);
    xiaotai_task_exit();
}

xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *c, xiaotai_task_t *task)
{
    if (!task) return XIAOTAI_ERR_INVALID_ARG;
    memset(task, 0, sizeof(*task));
    if (!c || !c->name || !*c->name || !c->entry || !c->stack_bytes ||
        (c->stack != XIAOTAI_MEM_BULK && c->stack != XIAOTAI_MEM_INTERNAL) ||
        c->priority == 0 || c->priority > OS_MAX_TASKS ||
        c->core < XIAOTAI_CORE_ANY || c->core > 1) return XIAOTAI_ERR_INVALID_ARG;
    if (!current()) return XIAOTAI_ERR_INVALID_STATE;
    if (c->stack_bytes > INT32_MAX - (PAGE_BYTES - 1U)) return XIAOTAI_ERR_INVALID_SIZE;
    uint32_t bytes = (c->stack_bytes + PAGE_BYTES - 1U) & ~(PAGE_BYTES - 1U);
    if (bytes < MIN_STACK) bytes = MIN_STACK;

    xiaotai_err_t err = ensure_reaper();
    if (err != XIAOTAI_OK) return err;
    /* BR28 max_align_t is less aligned than the embedded signal. */
    worker_t *w = xiaotai_mem_aligned(XIAOTAI_MEM_INTERNAL, _Alignof(worker_t), sizeof(*w));
    if (!w) return XIAOTAI_ERR_NO_MEM;
    memset(w, 0, sizeof(*w));
    OS_STK *stack = xiaotai_mem_aligned(c->stack, PAGE_BYTES, bytes);
    if (!stack) {
        xiaotai_mem_free(w);
        return XIAOTAI_ERR_NO_MEM;
    }
    err = xiaotai_signal_init(&w->notice.signal);
    if (err != XIAOTAI_OK) {
        xiaotai_mem_free(stack);
        xiaotai_mem_free(w);
        return err;
    }
    w->entry = c->entry;
    w->arg = c->arg;
    spin_lock(&s_lock);
    if (s_serial == UINT32_MAX) {
        spin_unlock(&s_lock);
        xiaotai_signal_deinit(&w->notice.signal);
        xiaotai_mem_free(stack);
        xiaotai_mem_free(w);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    w->notice.serial = ++s_serial;
    w->next = s_workers;
    s_workers = w;
    spin_unlock(&s_lock);

    /* The kernel retains the name pointer and deletes by name. Give even
     * concurrent tasks with the same diagnostic label distinct names. */
    size_t i = 0;
    while (i < sizeof(w->name) - 10 && c->name[i]) {
        w->name[i] = c->name[i];
        ++i;
    }
    w->name[i++] = '.';
    for (int shift = 28; shift >= 0; shift -= 4)
        w->name[i++] = "0123456789abcdef"[(w->notice.serial >> shift) & 15U];
    publish(task, &w->tcb, w->notice.serial);
    int rc = start(&w->tcb, stack, bytes, c->priority, c->core, w->name, run, w);
    spin_lock(&s_lock);
    if (rc != OS_NO_ERR) {
        worker_t **link = &s_workers;
        while (*link != w) link = &(*link)->next;
        *link = w->next;
        spin_unlock(&s_lock);
        memset(task, 0, sizeof(*task));
        release(w);
        return XIAOTAI_FAIL;
    }
    w->created = true;
    bool wake = reclaimable(w);
    spin_unlock(&s_lock);
    if (wake) xiaotai_signal_give(&s_wake);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_task_set_current_priority(unsigned priority, unsigned *previous)
{
    if (!priority || priority > OS_MAX_TASKS) return XIAOTAI_ERR_INVALID_ARG;
    OS_TCB *self = current();
    if (!self) return XIAOTAI_ERR_INVALID_STATE;
    uCOS_ENTER_CRITICAL();
    unsigned old = self->OSTCBPrio;
    uCOS_EXIT_CRITICAL();
    if (OSTaskChangePrio(OS_TASK_SELF, (uint8_t)priority) != OS_NO_ERR) return XIAOTAI_FAIL;
    if (previous) *previous = old;
    return XIAOTAI_OK;
}

uint32_t xiaotai_task_current_stack_free(void)
{
    /* uxTaskStackDepth reports capacity, not the least free stack. */
    return 0;
}

xiaotai_err_t xiaotai_require_internal_stack(const char *operation)
{
    (void)operation;
    unsigned char probe = 0;
    return current() && !xiaotai_mem_is_external(&probe) ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}
