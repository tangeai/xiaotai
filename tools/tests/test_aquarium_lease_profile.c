/* Verify per-worker attributable profiler ownership with concurrent host threads
 * across two mock cores and slot-exhaustion rejection for a third worker. */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define portNUM_PROCESSORS 2
#define DRAM_ATTR
#define IRAM_ATTR
enum { STARTER_SCRIPT_PROFILE_SLOTS=2, STARTER_SCRIPT_SWITCH_SLOTS=10 };
typedef void *TaskHandle_t;
typedef unsigned UBaseType_t;
typedef struct {
    uint32_t residency_us, tick_us, probe_cycles, probe_reads, offcore_us, switch_boundaries;
} starter_script_profile_report_t;
typedef struct { uint32_t at_us, span_us; uintptr_t handle; } starter_script_switch_span_t;
typedef struct {
    uint32_t window_us, overflow, overflow_us;
    unsigned core, count;
    starter_script_switch_span_t longest;
    starter_script_switch_span_t span[STARTER_SCRIPT_SWITCH_SLOTS];
} starter_script_switch_trace_t;

static _Thread_local unsigned core;
static _Thread_local unsigned task_index;
static unsigned tasks[3];
static TaskHandle_t volatile pxCurrentTCBs[portNUM_PROCESSORS];
static TaskHandle_t xTaskGetCurrentTaskHandle(void) { return &tasks[task_index]; }
static unsigned esp_cpu_get_core_id(void) { return core; }
static uint32_t esp_timer_get_time(void) { return 100; }
static unsigned portSET_INTERRUPT_MASK_FROM_ISR(void) { return 0; }
static void portCLEAR_INTERRUPT_MASK_FROM_ISR(unsigned mask) { (void)mask; }

#include "profile-owner.inc"

static void *third_worker(void *unused)
{
    (void)unused;
    core=1;
    task_index=2;
    assert(!starter_script_profile_begin());
    return NULL;
}

static void *second_worker(void *unused)
{
    (void)unused;
    core=1;
    task_index=1;
    pxCurrentTCBs[1]=&tasks[1];
    assert(starter_script_profile_begin());
    assert(!starter_script_profile_begin());
    pthread_t third;
    assert(!pthread_create(&third,NULL,third_worker,NULL));
    assert(!pthread_join(third,NULL));
    assert(find_profile_slot(&tasks[1])!=NULL);
    starter_script_profile_end();
    assert(find_profile_slot(&tasks[1])==NULL);
    return NULL;
}

int main(void)
{
    core=0;
    task_index=0;
    pxCurrentTCBs[0]=&tasks[0];
    assert(starter_script_profile_begin());
    assert(!starter_script_profile_begin());
    pthread_t second;
    assert(!pthread_create(&second,NULL,second_worker,NULL));
    assert(!pthread_join(second,NULL));
    assert(find_profile_slot(&tasks[0])!=NULL);
    starter_script_profile_end();
    assert(find_profile_slot(&tasks[0])==NULL);
    puts("target accounting gate: two independent workers acquire attributable CPU slots concurrently; third is rejected");
}
