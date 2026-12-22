/* Product records, not kernel name-list traversal, are the join authority.
 * The existing control/media loops serialize SDK deletion. No blocking SDK call
 * runs inside our SMP critical section. Reuse a name only after DONE. */
#define BYLE_REAP_SLOTS 12U
#define BYLE_REAP_NAME_BYTES 32U
enum { THREAD_EMPTY, THREAD_STARTING, THREAD_LIVE, THREAD_EXITED,
       THREAD_DELETING, THREAD_DONE, THREAD_FAULT };
typedef struct {
    char name[BYLE_REAP_NAME_BYTES];
    void *tcb;
    void (*entry)(void *);
    void *argument;
    unsigned state;
} byle_reap_t;
static byle_reap_t s_reap[BYLE_REAP_SLOTS];
static unsigned s_reap_queued, s_reap_done, s_reap_external, s_reap_errors;
static uint32_t s_reap_started;
static bool s_reap_active, s_reap_tripped;
static void byle_thread_exit(void);

static byle_reap_t *byle_thread_find(const char *name)
{
    for (unsigned i=0; i<BYLE_REAP_SLOTS; ++i)
        if (s_reap[i].state && strcmp(s_reap[i].name,name)==0) return &s_reap[i];
    return NULL;
}

static byle_reap_t *byle_thread_reserve(const char *name, void (*entry)(void *), void *arg)
{
    if (!name || strlen(name)>=BYLE_REAP_NAME_BYTES) return NULL;
    CPU_CRITICAL_ENTER();
    byle_reap_t *p=byle_thread_find(name);
    if (p && p->state!=THREAD_DONE) { CPU_CRITICAL_EXIT(); return NULL; }
    if (!p) for (unsigned i=0;i<BYLE_REAP_SLOTS;++i)
        if (!s_reap[i].state || s_reap[i].state==THREAD_DONE) { p=&s_reap[i]; break; }
    if (p) {
        *p=(byle_reap_t){.state=THREAD_STARTING,.entry=entry,.argument=arg};
        strcpy(p->name,name);
    } else ++s_reap_errors;
    CPU_CRITICAL_EXIT();
    return p;
}

static void byle_thread_run(void *argument)
{
    byle_reap_t *p=argument;
    /* SELF is a constant-time current-core lookup in this pinned SDK. */
    void *self=os_task_get_handle(OS_TASK_SELF);
    CPU_CRITICAL_ENTER();
    p->tcb=self; p->state=THREAD_LIVE;
    void (*entry)(void *)=p->entry; void *arg=p->argument;
    CPU_CRITICAL_EXIT();
    entry(arg);
    byle_thread_exit();
}

/* Called by media task/its bounded join loop, independently of control.
 * A stopped/corrupt kernel cannot be preempted by a C timeout: hardware WDT
 * remains the last resort. When scheduling works, reset instead of wedging
 * both the control and media lifetimes on an SDK delete. */
void byle_reaper_guard(void)
{
    uint32_t now=rtos_get_time();
    CPU_CRITICAL_ENTER();
    bool expired=s_reap_active && (uint32_t)(now-s_reap_started)>=750U;
    bool reset=expired && !s_reap_tripped;
    if (reset) { s_reap_tripped=true; ++s_reap_errors; }
    CPU_CRITICAL_EXIT();
    if (reset) { BK_LOGE(TAG,"XLC reap deadline; reboot\n"); bk_reboot(); }
}

static bool byle_task_delete_self(int *result)
{
    const char *name=os_current_task();
    void *self=os_task_get_handle(OS_TASK_SELF);
    CPU_CRITICAL_ENTER();
    byle_reap_t *p=name ? byle_thread_find(name) : NULL;
    CPU_CRITICAL_EXIT();
    if (!p && name) p=byle_thread_reserve(name,NULL,NULL); /* SDK-created boot task */
    bool ok=p && self;
    if (ok) {
        CPU_CRITICAL_ENTER();
        p->tcb=self; p->state=THREAD_EXITED; ++s_reap_queued;
        CPU_CRITICAL_EXIT();
    }
    if (result) *result=ok ? 0 : -1;
    return ok;
}

void byle_reap_threads(void)
{
    const char *caller=os_current_task();
    if (!caller || (strcmp(caller,"xiaotai_control") && strcmp(caller,"xiaotai_rtc_media"))) return;
    for (unsigned i=0;i<BYLE_REAP_SLOTS;++i) {
        uint32_t now=rtos_get_time();
        char name[BYLE_REAP_NAME_BYTES];
        CPU_CRITICAL_ENTER();
        byle_reap_t *p=&s_reap[i];
        bool ready=p->state==THREAD_EXITED && !s_reap_tripped && !s_reap_active;
        if (ready) { strcpy(name,p->name); p->state=THREAD_DELETING; s_reap_started=now; s_reap_active=true; }
        CPU_CRITICAL_EXIT();
        if (!ready) continue;
        /* Stable product name; SDK lookup/delete is protected by os_lock.
         * No unprotected pre/post os_task_get_handle(name) scans of TCB lists. */
        int rc=os_task_del(name);
        CPU_CRITICAL_ENTER();
        s_reap_active=false;
        if (rc==0 || rc==14) {
            p->tcb=NULL; p->state=THREAD_DONE;
            if (rc==0) ++s_reap_done; else ++s_reap_external;
        } else { p->state=THREAD_FAULT; ++s_reap_errors; }
        CPU_CRITICAL_EXIT();
        BK_LOGI(TAG,"XLC reap name=%s rc=%d\n",name,rc);
    }
}

int byle_wait_thread_deleted(const char *name, uint32_t timeout_ms)
{
    uint32_t start=rtos_get_time();
    for (;;) {
        byle_reaper_guard();
        CPU_CRITICAL_ENTER();
        byle_reap_t *p=byle_thread_find(name);
        bool done=p && p->state==THREAD_DONE;
        bool failed=p && p->state==THREAD_FAULT;
        CPU_CRITICAL_EXIT();
        if (done) return 0;
        if (failed || (uint32_t)(rtos_get_time()-start)>=timeout_ms) return -1;
        os_time_dly(1);
    }
}

extern uint32_t xiaotai_stack_registry_mask(void);
void byle_log_thread_balance(void)
{
    CPU_CRITICAL_ENTER();
    unsigned pending=0,phase=0;
    for (unsigned i=0;i<BYLE_REAP_SLOTS;++i) {
        unsigned state=s_reap[i].state;
        pending+=state>=THREAD_EXITED && state!=THREAD_DONE;
        if (state==THREAD_DELETING) phase=i+1U;
    }
    unsigned queued=s_reap_queued,done=s_reap_done,external=s_reap_external,errors=s_reap_errors;
    CPU_CRITICAL_EXIT();
    uint32_t mask=xiaotai_stack_registry_mask(); unsigned used=0;
    for (uint32_t b=mask;b;b&=b-1U) ++used;
    BK_LOGI(TAG,"XLC slots used=%u mask=%08x queued=%u reaped=%u external=%u pending=%u errors=%u drop=%u\n",
            used,(unsigned)mask,queued,done,external,pending,errors,xiaotai_log_dropped());
    if (phase) BK_LOGI(TAG,"XLC reap phase=%u\n",phase);
}

static void byle_thread_exit(void)
{
    /* Log before publication: the record then belongs to the reaper. */
    BK_LOGI(TAG,"XLC exit name=%s\n",os_current_task());
    int result; (void)byle_task_delete_self(&result);
    for (;;) os_time_dly(1000);
}
