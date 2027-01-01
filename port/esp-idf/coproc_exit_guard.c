// SPDX-License-Identifier: MIT
/* IDF 6.1.1 RISC-V FreeRTOS: a lazy save can still advance the old
 * owner's pxStack after the other idle task restored it for vPortFreeStack.
 * Protect self-deletion only, before IDF can delegate WithCaps cleanup
 * to another task. Cross-core deletion of other tasks still relies on IDF. */
#ifndef XIAOTAI_COPROC_EXIT_TEST
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "riscv/rvruntime-frames.h"
#include "riscv/rv_utils.h"
#if SOC_CPU_HAS_HWLOOP
#include "riscv/csr_hwlp.h"
#endif
#endif

#if portNUM_PROCESSORS == 2 && SOC_CPU_COPROC_NUM > 0
/* Private ABI of FreeRTOS-Kernel/portable/riscv/port.c. */
extern StaticTask_t *port_uxCoprocOwner[portNUM_PROCESSORS][SOC_CPU_COPROC_NUM];

static void disable_coproc(unsigned slot)
{
#if SOC_CPU_HAS_FPU
    if (slot == FPU_COPROC_IDX) rv_utils_disable_fpu();
#endif
#if SOC_CPU_HAS_PIE
    if (slot == PIE_COPROC_IDX) rv_utils_disable_pie();
#endif
#if SOC_CPU_HAS_DSP
    if (slot == DSP_COPROC_IDX) rv_utils_disable_dsp();
#endif
#if SOC_CPU_HAS_HWLOOP
    /* IDF normally saves HWLP eagerly and leaves this owner slot empty. */
    if (slot == HWLP_COPROC_IDX) RV_WRITE_CSR(CSR_HWLP_STATE_REG, HWLP_OFF_STATE);
#endif
}

static void release_owned(StaticTask_t **owners, StaticTask_t *self)
{
    for (unsigned i = 0; i < SOC_CPU_COPROC_NUM; ++i) {
        if (__atomic_load_n(&owners[i], __ATOMIC_RELAXED) != self) continue;
        /* The running task cannot be reclaimed yet. Local masking excludes
         * switches here. Publish the empty slot before handing off deletion. */
        __atomic_store_n(&owners[i], NULL, __ATOMIC_RELEASE);
        disable_coproc(i);
    }
}

static void release_self_if_needed(TaskHandle_t task)
{
    if (!task || task == xTaskGetCurrentTaskHandle()) {
        UBaseType_t saved = portSET_INTERRUPT_MASK_FROM_ISR();
        int core = xPortGetCoreID();
        TaskHandle_t self = xTaskGetCurrentTaskHandle();
        if (self != NULL) release_owned(port_uxCoprocOwner[core], (StaticTask_t *)self);
        portCLEAR_INTERRUPT_MASK_FROM_ISR(saved);
    }
}

void __real_vTaskDelete(TaskHandle_t task);
void __real_vTaskDeleteWithCaps(TaskHandle_t task);

void __wrap_vTaskDelete(TaskHandle_t task)
{
    release_self_if_needed(task);
    __real_vTaskDelete(task);
}

void __wrap_vTaskDeleteWithCaps(TaskHandle_t task)
{
    release_self_if_needed(task);
    __real_vTaskDeleteWithCaps(task);
}
#endif
