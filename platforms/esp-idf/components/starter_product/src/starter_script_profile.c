/* Scoped scheduler accounting for the non-SMP ESP-IDF 6.1.1 Xtensa port.
 * Keep the hook and its data in internal memory: a switch may run cache-off. */
#include <stdint.h>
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

static DRAM_ATTR TaskHandle_t volatile s_owner;
static DRAM_ATTR volatile uint32_t s_run_us[portNUM_PROCESSORS],s_since[portNUM_PROCESSORS];

void IRAM_ATTR __wrap_vTaskSwitchContext(void)
{
    TaskHandle_t owner=s_owner;
    if (!owner) {
        __real_vTaskSwitchContext();
        return;
    }
    unsigned cpu=esp_cpu_get_core_id();
    bool previous=pxCurrentTCBs[cpu]==owner;
    if (previous) s_run_us[cpu]+=(uint32_t)esp_timer_get_time()-s_since[cpu];
    __real_vTaskSwitchContext();
    if (pxCurrentTCBs[cpu]==owner) s_since[cpu]=(uint32_t)esp_timer_get_time();
}

void starter_script_profile_begin(void)
{
    TaskHandle_t current=xTaskGetCurrentTaskHandle();
    UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    unsigned cpu=esp_cpu_get_core_id();
    for (unsigned i=0;i<portNUM_PROCESSORS;++i) s_run_us[i]=0;
    s_since[cpu]=(uint32_t)esp_timer_get_time();
    s_owner=current;
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
}

uint64_t starter_script_profile_us(void *unused)
{
    (void)unused;
    UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    unsigned cpu=esp_cpu_get_core_id();
    uint32_t sum=(uint32_t)esp_timer_get_time()-s_since[cpu];
    for (unsigned i=0;i<portNUM_PROCESSORS;++i) sum+=s_run_us[i];
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
    return sum;
}

void starter_script_profile_end(void)
{
    UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    s_owner=NULL;
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
}
