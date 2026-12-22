/* SDK os_task_del_req(SELF) reads a flag; it does not request deletion.
 * A different task must call os_task_del after the exiting worker parks.
 * Reuse the control loop; no extra task, allocation or SDK kill queue. */
#define BYLE_REAP_SLOTS 8U
#define BYLE_REAP_NAME_BYTES 32U
typedef struct { char name[BYLE_REAP_NAME_BYTES]; void *tcb; } byle_reap_t;
static byle_reap_t s_reap[BYLE_REAP_SLOTS];
static bool s_reaping;
static unsigned s_reap_queued, s_reap_done, s_reap_external, s_reap_errors;

static bool byle_task_delete_self(int *result)
{
    const char *name = os_current_task();
    void *tcb = name != NULL ? os_task_get_handle(name) : NULL;
    if (name == NULL || tcb == NULL || strlen(name) >= BYLE_REAP_NAME_BYTES) {
        if (result != NULL) *result = -1;
        return false;
    }
    bool queued = false;
    CPU_CRITICAL_ENTER();
    for (unsigned i = 0; i < BYLE_REAP_SLOTS; ++i) {
        if (s_reap[i].tcb != NULL) continue;
        strcpy(s_reap[i].name, name);
        s_reap[i].tcb = tcb;
        ++s_reap_queued;
        queued = true;
        break;
    }
    if (!queued) ++s_reap_errors;
    CPU_CRITICAL_EXIT();
    if (result != NULL) *result = queued ? 0 : -1;
    return queued;
}

void byle_reap_threads(void)
{
    CPU_CRITICAL_ENTER();
    if (s_reaping) { CPU_CRITICAL_EXIT(); return; }
    s_reaping = true;
    CPU_CRITICAL_EXIT();
    for (unsigned i = 0; i < BYLE_REAP_SLOTS; ++i) {
        CPU_CRITICAL_ENTER();
        void *tcb = s_reap[i].tcb;
        char name[BYLE_REAP_NAME_BYTES];
        if (tcb != NULL) strcpy(name, s_reap[i].name);
        CPU_CRITICAL_EXIT();
        if (tcb == NULL) continue;
        /* Never reap this caller or a replacement task with the same name. */
        if (strcmp(os_current_task(), name) == 0) continue;
        void *live = os_task_get_handle(name);
        int rc = live == tcb ? os_task_del(name) : 0;
        bool gone = os_task_get_handle(name) != tcb;
        CPU_CRITICAL_ENTER();
        if (gone) {
            s_reap[i].tcb = NULL;
            if (live == tcb && rc == 0) ++s_reap_done;
            else ++s_reap_external;
        } else ++s_reap_errors;
        CPU_CRITICAL_EXIT();
        BK_LOGI(TAG, "XLC reap name=%s gone=%u rc=%d\n", name, gone, rc);
    }
    CPU_CRITICAL_ENTER();
    s_reaping = false;
    CPU_CRITICAL_EXIT();
}

int byle_wait_thread_deleted(const char *name, uint32_t timeout_ms)
{
    for (uint32_t waited = 0;; waited += 10U) {
        byle_reap_threads();
        if (os_task_get_handle(name) == NULL) return 0;
        if (waited >= timeout_ms) return -1;
        os_time_dly(1);
    }
}

extern uint32_t xiaotai_stack_registry_mask(void);
void byle_log_thread_balance(void)
{
    unsigned pending = 0, queued, done, external, errors;
    CPU_CRITICAL_ENTER();
    for (unsigned i = 0; i < BYLE_REAP_SLOTS; ++i) pending += s_reap[i].tcb != NULL;
    queued = s_reap_queued; done = s_reap_done;
    external = s_reap_external; errors = s_reap_errors;
    CPU_CRITICAL_EXIT();
    uint32_t mask = xiaotai_stack_registry_mask();
    unsigned used = 0;
    for (uint32_t bits = mask; bits; bits &= bits - 1U) ++used;
    BK_LOGI(TAG, "XLC slots used=%u mask=%08x queued=%u reaped=%u external=%u pending=%u errors=%u\n",
            used, (unsigned)mask, queued, done, external, pending, errors);
}

static void byle_thread_exit(void)
{
    int result;
    bool queued = byle_task_delete_self(&result);
    BK_LOGI(TAG, "XLC exit name=%s queued=%u rc=%d\n", os_current_task(), queued, result);
    /* Reaper waits until the worker has descheduled before freeing its stack. */
    for (;;) os_time_dly(100);
}
