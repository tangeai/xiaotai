/* Scoped scheduler accounting for the non-SMP ESP-IDF 6.1.1 Xtensa port.
 * Keep the hook and its data in internal memory: a switch may run cache-off. */
#include <stdint.h>
#include <stdatomic.h>
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#if !CONFIG_IDF_TARGET_ESP32S3 || CONFIG_FREERTOS_SMP
#error "Script startup accounting requires the supported ESP32-S3 scheduler"
#endif

extern TaskHandle_t volatile pxCurrentTCBs[portNUM_PROCESSORS];
extern void __real_vTaskSwitchContext(void);

static DRAM_ATTR _Atomic(TaskHandle_t) s_owner;
static DRAM_ATTR _Atomic uint32_t s_run_us[portNUM_PROCESSORS];
/* Only the running task and switch wrapper on this core touch its timestamp.
 * The scheduler cannot migrate the task before switch-out publishes its sum. */
static DRAM_ATTR uint32_t s_since[portNUM_PROCESSORS];

void IRAM_ATTR __wrap_vTaskSwitchContext(void)
{
    TaskHandle_t owner=atomic_load_explicit(&s_owner,memory_order_acquire);
    if (!owner) {
        __real_vTaskSwitchContext();
        return;
    }
    unsigned cpu=esp_cpu_get_core_id();
    bool previous=pxCurrentTCBs[cpu]==owner;
    if (previous) {
        uint32_t sum=atomic_load_explicit(&s_run_us[cpu],memory_order_relaxed);
        sum+=(uint32_t)esp_timer_get_time()-s_since[cpu];
        atomic_store_explicit(&s_run_us[cpu],sum,memory_order_release);
    }
    __real_vTaskSwitchContext();
    if (pxCurrentTCBs[cpu]==owner) s_since[cpu]=(uint32_t)esp_timer_get_time();
}

bool starter_script_profile_begin(void)
{
    TaskHandle_t current=xTaskGetCurrentTaskHandle();
    UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    TaskHandle_t unowned=NULL;
    if (!atomic_compare_exchange_strong_explicit(&s_owner,&unowned,current,
                                                 memory_order_acq_rel,memory_order_relaxed)) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
        return false;
    }
    unsigned cpu=esp_cpu_get_core_id();
    for (unsigned i=0;i<portNUM_PROCESSORS;++i)
        atomic_store_explicit(&s_run_us[i],0,memory_order_relaxed);
    s_since[cpu]=(uint32_t)esp_timer_get_time();
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
    return true;
}

uint64_t starter_script_profile_us(void *unused)
{
    (void)unused;
    UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    unsigned cpu=esp_cpu_get_core_id();
    if (atomic_load_explicit(&s_owner,memory_order_acquire)!=pxCurrentTCBs[cpu] ||
        !pxCurrentTCBs[cpu]) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
        return UINT64_MAX;
    }
    uint32_t sum=(uint32_t)esp_timer_get_time()-s_since[cpu];
    for (unsigned i=0;i<portNUM_PROCESSORS;++i)
        sum+=atomic_load_explicit(&s_run_us[i],memory_order_acquire);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
    return sum;
}

void starter_script_profile_end(void)
{
    UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    if (atomic_load_explicit(&s_owner,memory_order_relaxed)==pxCurrentTCBs[esp_cpu_get_core_id()])
        atomic_store_explicit(&s_owner,NULL,memory_order_release);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
}
