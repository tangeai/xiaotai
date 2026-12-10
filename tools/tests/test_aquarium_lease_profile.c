/* Run the real acquisition gate with two host threads and two mock cores.
 * This proves mutual exclusion, not S3 scheduler/ISR timing accuracy. */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define portNUM_PROCESSORS 2
#define DRAM_ATTR
typedef void *TaskHandle_t;
typedef unsigned UBaseType_t;
typedef struct { unsigned residency_us; } starter_script_profile_report_t;

static _Thread_local unsigned core;
static unsigned tasks[2];
static TaskHandle_t xTaskGetCurrentTaskHandle(void) { return &tasks[core]; }
static unsigned esp_cpu_get_core_id(void) { return core; }
static uint32_t esp_timer_get_time(void) { return 100; }
static unsigned portSET_INTERRUPT_MASK_FROM_ISR(void) { return 0; }
static void portCLEAR_INTERRUPT_MASK_FROM_ISR(unsigned mask) { (void)mask; }

#include "profile-owner.inc"

static void *observe(void *unused)
{
    (void)unused;
    core=1;
    assert(!starter_script_profile_begin());
    return NULL;
}

int main(void)
{
    assert(starter_script_profile_begin());
    pthread_t second;
    assert(!pthread_create(&second,NULL,observe,NULL));
    assert(!pthread_join(second,NULL));
    assert(atomic_load(&s_owner)==xTaskGetCurrentTaskHandle());
    puts("target accounting gate: a second worker/other core cannot obtain CPU samples while the first owns the recorder");
}
