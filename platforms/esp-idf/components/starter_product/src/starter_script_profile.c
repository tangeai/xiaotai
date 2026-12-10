/* Scoped scheduler accounting for the non-SMP ESP-IDF 6.1.1 Xtensa port.
 * Keep the hook and its data in internal memory: a switch may run cache-off. */
#include "starter_script_profile.h"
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
extern BaseType_t __real_xTaskIncrementTick(void);
extern BaseType_t __real_xTaskIncrementTickOtherCores(void);

static DRAM_ATTR _Atomic(TaskHandle_t) s_owner;
static DRAM_ATTR _Atomic uint32_t s_run_us[portNUM_PROCESSORS];
/* Only the running task and switch wrapper on this core touch its timestamp.
 * The scheduler cannot migrate the task before switch-out publishes its sum. */
static DRAM_ATTR uint32_t s_since[portNUM_PROCESSORS];
static DRAM_ATTR uint32_t s_profile_started;
static DRAM_ATTR _Atomic uint32_t s_switch_boundaries[portNUM_PROCESSORS];
static DRAM_ATTR _Atomic uint32_t s_tick_us[portNUM_PROCESSORS];
static DRAM_ATTR _Atomic uint32_t s_probe_cycles[portNUM_PROCESSORS];
static DRAM_ATTR _Atomic uint32_t s_probe_reads[portNUM_PROCESSORS];
/* Written only by the profiling owner. The report describes the latest
 * clock reading, without VM cleanup or transport time after that reading. */
static DRAM_ATTR starter_script_profile_report_t s_recent;

/* This witness is armed only by the pinned Lua steady worker. Core 1 is its
 * sole writer until the owner snapshots it with local switching masked. */
static DRAM_ATTR bool s_trace_active;
static DRAM_ATTR uint32_t s_trace_armed, s_trace_segment_at;
static DRAM_ATTR TaskHandle_t s_trace_task;
static DRAM_ATTR starter_script_switch_trace_t s_switch_trace;

/* Published media workers and the kernel idle task persist until reset.
 * Dynamic SDK workers deliberately retain only a frame-local opaque handle. */
static const char *const s_known_names[]={
    "board_audio_tx","board_audio_rx","rtc_audio_tx","board_mjpeg","IDLE1"
};
static TaskHandle_t s_known_handles[sizeof(s_known_names)/sizeof(*s_known_names)];
static bool s_known_ready;

static void IRAM_ATTR trace_switch(TaskHandle_t before,TaskHandle_t after,TaskHandle_t owner,
                                   uint32_t switched_out,uint32_t switched_in)
{
    if (before==after) return;
    if (s_trace_task && s_trace_task==before) {
        const uint32_t elapsed=switched_out-s_trace_segment_at;
        if (elapsed>s_switch_trace.longest.span_us) {
            s_switch_trace.longest.at_us=s_trace_segment_at-s_trace_armed;
            s_switch_trace.longest.span_us=elapsed;
            s_switch_trace.longest.handle=(uintptr_t)s_trace_task;
        }
        if (s_switch_trace.count<STARTER_SCRIPT_SWITCH_SLOTS) {
            starter_script_switch_span_t *span=&s_switch_trace.span[s_switch_trace.count++];
            span->at_us=s_trace_segment_at-s_trace_armed;
            span->span_us=elapsed;
            span->handle=(uintptr_t)s_trace_task;
        } else {
            ++s_switch_trace.overflow;
            s_switch_trace.overflow_us+=elapsed;
        }
    }
    s_trace_task=after!=owner?after:NULL;
    s_trace_segment_at=switched_in;
}

static BaseType_t IRAM_ATTR measure_kernel_tick(BaseType_t (*increment)(void))
{
    TaskHandle_t owner=atomic_load_explicit(&s_owner,memory_order_acquire);
    if (!owner || !xPortInIsrContext()) return increment();
    const unsigned core=esp_cpu_get_core_id();
    if (pxCurrentTCBs[core]!=owner) return increment();
    const uint32_t started=(uint32_t)esp_timer_get_time();
    const BaseType_t result=increment();
    const uint32_t elapsed=(uint32_t)esp_timer_get_time()-started;
    atomic_store_explicit(&s_tick_us[core],
        atomic_load_explicit(&s_tick_us[core],memory_order_relaxed)+elapsed,memory_order_relaxed);
    return result;
}

BaseType_t IRAM_ATTR __wrap_xTaskIncrementTick(void)
{
    return measure_kernel_tick(__real_xTaskIncrementTick);
}

BaseType_t IRAM_ATTR __wrap_xTaskIncrementTickOtherCores(void)
{
    return measure_kernel_tick(__real_xTaskIncrementTickOtherCores);
}

void IRAM_ATTR __wrap_vTaskSwitchContext(void)
{
    TaskHandle_t owner=atomic_load_explicit(&s_owner,memory_order_acquire);
    if (!owner) {
        __real_vTaskSwitchContext();
        return;
    }
    unsigned cpu=esp_cpu_get_core_id();
    const bool tracing=cpu==1 && s_trace_active;
    TaskHandle_t before=pxCurrentTCBs[cpu];
    const bool previous=before==owner;
    const uint32_t outgoing=previous || tracing?(uint32_t)esp_timer_get_time():0;
    if (previous) {
        uint32_t sum=atomic_load_explicit(&s_run_us[cpu],memory_order_relaxed);
        sum+=outgoing-s_since[cpu];
        atomic_store_explicit(&s_run_us[cpu],sum,memory_order_release);
        uint32_t count=atomic_load_explicit(&s_switch_boundaries[cpu],memory_order_relaxed);
        atomic_store_explicit(&s_switch_boundaries[cpu],count+1,memory_order_relaxed);
    }
    __real_vTaskSwitchContext();
    TaskHandle_t after=pxCurrentTCBs[cpu];
    if (after==owner || (tracing && before!=after)) {
        const uint32_t incoming=(uint32_t)esp_timer_get_time();
        if (after==owner) s_since[cpu]=incoming;
        if (tracing) trace_switch(before,after,owner,outgoing,incoming);
    }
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
    for (unsigned i=0;i<portNUM_PROCESSORS;++i) {
        atomic_store_explicit(&s_run_us[i],0,memory_order_relaxed);
        atomic_store_explicit(&s_switch_boundaries[i],0,memory_order_relaxed);
        atomic_store_explicit(&s_tick_us[i],0,memory_order_relaxed);
        atomic_store_explicit(&s_probe_cycles[i],0,memory_order_relaxed);
        atomic_store_explicit(&s_probe_reads[i],0,memory_order_relaxed);
    }
    s_recent=(starter_script_profile_report_t){0};
    s_profile_started=s_since[cpu]=(uint32_t)esp_timer_get_time();
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
    return true;
}

uint64_t starter_script_profile_us(void *unused)
{
    (void)unused;
    UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    const uint32_t started=esp_cpu_get_cycle_count();
    unsigned cpu=esp_cpu_get_core_id();
    if (atomic_load_explicit(&s_owner,memory_order_acquire)!=pxCurrentTCBs[cpu] ||
        !pxCurrentTCBs[cpu]) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
        return UINT64_MAX;
    }
    const uint32_t now=(uint32_t)esp_timer_get_time();
    starter_script_profile_report_t report={.residency_us=now-s_since[cpu]};
    for (unsigned i=0;i<portNUM_PROCESSORS;++i) {
        report.residency_us+=atomic_load_explicit(&s_run_us[i],memory_order_acquire);
        report.tick_us+=atomic_load_explicit(&s_tick_us[i],memory_order_relaxed);
        report.probe_cycles+=atomic_load_explicit(&s_probe_cycles[i],memory_order_relaxed);
        report.probe_reads+=atomic_load_explicit(&s_probe_reads[i],memory_order_relaxed);
        report.switch_boundaries+=atomic_load_explicit(&s_switch_boundaries[i],memory_order_relaxed);
    }
    /* The complement includes switch work outside the tracked owner, not
     * just time spent executing other tasks. Unsampled tail time is excluded. */
    const uint32_t elapsed_us=now-s_profile_started;
    report.offcore_us=elapsed_us>=report.residency_us?elapsed_us-report.residency_us:0;
    /* Only completed probes precede this residency stamp. */
    const uint32_t count=atomic_load_explicit(&s_probe_reads[cpu],memory_order_relaxed);
    atomic_store_explicit(&s_probe_reads[cpu],count+1,memory_order_relaxed);
    s_recent=report;
    uint32_t excluded=report.tick_us;
#ifndef CONFIG_PM_ENABLE
    excluded+=report.probe_cycles/CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
#endif
    const uint32_t elapsed=esp_cpu_get_cycle_count()-started;
    atomic_store_explicit(&s_probe_cycles[cpu],
        atomic_load_explicit(&s_probe_cycles[cpu],memory_order_relaxed)+elapsed,memory_order_relaxed);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
    return report.residency_us>excluded?report.residency_us-excluded:0;
}

starter_script_profile_report_t starter_script_profile_report(void)
{
    return s_recent;
}

void starter_script_profile_end(void)
{
    UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    if (atomic_load_explicit(&s_owner,memory_order_relaxed)==pxCurrentTCBs[esp_cpu_get_core_id()]) {
        if (esp_cpu_get_core_id()==1) s_trace_active=false;
        atomic_store_explicit(&s_owner,NULL,memory_order_release);
    }
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
}

void starter_script_profile_trace_prime(void)
{
    if (!s_known_ready) {
        for (unsigned i=0;i<sizeof(s_known_handles)/sizeof(*s_known_handles);++i)
            s_known_handles[i]=xTaskGetHandle(s_known_names[i]);
        s_known_ready=true;
    }
}

void starter_script_profile_trace_start(void)
{
    const UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    if (esp_cpu_get_core_id()==1 &&
            atomic_load_explicit(&s_owner,memory_order_relaxed)==pxCurrentTCBs[1]) {
        s_switch_trace.count=s_switch_trace.overflow=s_switch_trace.overflow_us=0;
        s_switch_trace.longest=(starter_script_switch_span_t){0};
        s_trace_task=NULL;
        s_trace_armed=(uint32_t)esp_timer_get_time();
        s_trace_active=true;
    }
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
}

starter_script_switch_trace_t starter_script_profile_trace_snapshot(void)
{
    starter_script_switch_trace_t trace={0};
    const UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    if (esp_cpu_get_core_id()==1 && s_trace_active) {
        s_trace_active=false;
        s_switch_trace.window_us=(uint32_t)esp_timer_get_time()-s_trace_armed;
        trace=s_switch_trace;
    }
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
    return trace;
}

const char *starter_script_profile_task_label(uintptr_t handle)
{
    for (unsigned i=0;i<sizeof(s_known_handles)/sizeof(*s_known_handles);++i)
        if (handle && handle==(uintptr_t)s_known_handles[i]) return s_known_names[i];
    return "unknown";
}
