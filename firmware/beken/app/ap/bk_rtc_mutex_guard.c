/* SPDX-License-Identifier: MIT */
/* BK7258 SMP linker-wrap guard preventing per-init mutex SRAM + spinlock leak
 * in prebuilt BK7258 RTC static archive (unpaired rtos_init_mutex on internal
 * refresh lock across repeated init/uninit lifecycles).
 *
 * Linked via:
 *   -Wl,--wrap=TiRtcInit
 *   -Wl,--wrap=rtos_init_mutex
 *   -Wl,--wrap=rtos_deinit_mutex
 *
 * Concurrency & safety invariants:
 *   - rtos_enter_critical() only protects brief O(16) table lookups/updates.
 *   - __real_rtos_init_mutex() / __real_rtos_deinit_mutex() are NEVER invoked
 *     while holding a critical section (avoids heap alloc/assert with IRQ off).
 *   - Pre-scheduler boot calls bypass FreeRTOS task queries via depth/count
 *     fast paths (both zero before first RTC init).
 *   - Once upstream SDK pairs rtos_deinit_mutex or guards one-time init, this
 *     wrapper automatically degenerates into a zero-side-effect pass-through.
 */

#include "bk_rtc_mutex_guard_core.h"

#include <FreeRTOS.h>
#include <os/os.h>
#include <task.h>

extern int __real_TiRtcInit(void);
extern bk_err_t __real_rtos_init_mutex(beken_mutex_t *mutex);
extern bk_err_t __real_rtos_deinit_mutex(beken_mutex_t *mutex);

static bk_rtc_mutex_guard_t s_guard;

static void *current_task_token(void)
{
    if (xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED) {
        return NULL;
    }
    if (rtos_is_in_interrupt_context()) {
        return NULL;
    }
    return (void *)xTaskGetCurrentTaskHandle();
}

static bool guard_is_armed(void)
{
    const uint32_t flags = rtos_enter_critical();
    const bool armed = (s_guard.depth > 0U);
    rtos_exit_critical(flags);
    return armed;
}

int __wrap_TiRtcInit(void)
{
    void *const task = current_task_token();
    bool entered = false;

    if (task != NULL) {
        const uint32_t flags = rtos_enter_critical();
        entered = bk_rtc_mutex_guard_enter(&s_guard, task);
        rtos_exit_critical(flags);
    }

    const int rc = __real_TiRtcInit();

    if (entered) {
        const uint32_t flags = rtos_enter_critical();
        bk_rtc_mutex_guard_leave(&s_guard, task);
        rtos_exit_critical(flags);
    }
    return rc;
}

bk_err_t __wrap_rtos_init_mutex(beken_mutex_t *mutex)
{
    if (!mutex || !guard_is_armed()) {
        return __real_rtos_init_mutex(mutex);
    }

    void *const task = current_task_token();
    if (!task) {
        return __real_rtos_init_mutex(mutex);
    }

    bool in_scope = false;
    bool reuse = false;
    uint32_t flags = rtos_enter_critical();
    in_scope = bk_rtc_mutex_guard_in_scope(&s_guard, task);
    if (in_scope) {
        reuse = bk_rtc_mutex_guard_try_reuse(&s_guard, task, (void *)mutex, (void *)(*mutex));
    }
    rtos_exit_critical(flags);

    if (reuse) {
        return kNoErr;
    }

    const bk_err_t rc = __real_rtos_init_mutex(mutex);
    if (in_scope && rc == kNoErr && *mutex != NULL) {
        void *const handle = (void *)(*mutex);
        flags = rtos_enter_critical();
        (void)bk_rtc_mutex_guard_record(&s_guard, task, (void *)mutex, handle);
        rtos_exit_critical(flags);
    }
    return rc;
}

bk_err_t __wrap_rtos_deinit_mutex(beken_mutex_t *mutex)
{
    if (!mutex) {
        return __real_rtos_deinit_mutex(mutex);
    }

    const uint32_t flags = rtos_enter_critical();
    if (s_guard.active_count > 0U) {
        (void)bk_rtc_mutex_guard_untrack(&s_guard, (void *)mutex, (void *)(*mutex));
    }
    rtos_exit_critical(flags);

    return __real_rtos_deinit_mutex(mutex);
}
