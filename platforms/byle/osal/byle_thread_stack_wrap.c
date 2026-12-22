/* --wrap=os_task_create adapter: assign per-role thread stack budgets at the
 * task-create boundary, as an alternative to rewriting the TiRTC IR (the
 * patch_tgtrp_stack.awk path). Off by default; when XIAOTAI_THREAD_STACK_WRAP=0
 * this is a pure pass-through to the real os_task_create, so behaviour is
 * unchanged.
 *
 * Role -> creation order (confirmed on hardware CORD-32 and by the serial log):
 *   rtc_thread ordinal 0 -> signal            (8 KiB)
 *   rtc_thread ordinal 1 -> shared_connection (4/16 KiB, per RTC_STACK_TUNE)
 *   rtc_thread ordinal 2+ -> peer_connection  (12/16 KiB, per RTC_STACK_TUNE)
 *   tg_taskq              -> 4096
 * The budgets mirror byle_osal.c constants; no new numbers are introduced. */
#include "byle_compat.h"
#include "os/os_api.h"
#include <string.h>

#ifndef XIAOTAI_THREAD_STACK_WRAP
#define XIAOTAI_THREAD_STACK_WRAP 0
#endif

/* Mirrors byle_osal.c (do not introduce new values). */
#define BYLE_TGTRP_SIGNAL_STACK_BYTES (8 * 1024)
#if XIAOTAI_RTC_STACK_TUNE
#define BYLE_TGTRP_SHARED_CONNECTION_STACK_BYTES (4 * 1024)
#define BYLE_TGTRP_PEER_CONNECTION_STACK_BYTES (12 * 1024)
#else
#define BYLE_TGTRP_SHARED_CONNECTION_STACK_BYTES (16 * 1024)
#define BYLE_TGTRP_PEER_CONNECTION_STACK_BYTES (16 * 1024)
#endif
#define BYLE_TG_TASKQ_STACK_BYTES 4096

extern int __real_os_task_create(void (*task)(void *p_arg), void *p_arg,
                                 u8 prio, u32 stksize, int qsize,
                                 const char *name);

int __wrap_os_task_create(void (*task)(void *p_arg), void *p_arg,
                          u8 prio, u32 stksize, int qsize,
                          const char *name)
{
#if XIAOTAI_THREAD_STACK_WRAP
    static unsigned s_rtc_ordinal;
    if (name != NULL && strncmp(name, "rtc_thread", 10) == 0) {
        unsigned ordinal = s_rtc_ordinal++;
        if (ordinal == 0U) {
            stksize = BYLE_TGTRP_SIGNAL_STACK_BYTES;
        } else if (ordinal == 1U) {
            stksize = BYLE_TGTRP_SHARED_CONNECTION_STACK_BYTES;
        } else {
            stksize = BYLE_TGTRP_PEER_CONNECTION_STACK_BYTES;
        }
    } else if (name != NULL && strncmp(name, "tg_taskq", 8) == 0) {
        stksize = BYLE_TG_TASKQ_STACK_BYTES;
    }
#else
    (void)name;
#endif
    return __real_os_task_create(task, p_arg, prio, stksize, qsize, name);
}
