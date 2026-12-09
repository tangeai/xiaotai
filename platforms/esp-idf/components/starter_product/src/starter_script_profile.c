/* Scoped per-worker scheduler accounting for the non-SMP ESP-IDF 6.1.1 Xtensa port.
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

/* Each profiled worker owns one independent slot in internal DRAM. Only the
 * owning task and switch wrapper on its current core touch since/trace fields;
 * atomic owner release happens only after the worker stops reading its slot. */
typedef struct {
    _Atomic(TaskHandle_t) owner;
    _Atomic uint32_t run_us[portNUM_PROCESSORS];
    uint32_t since[portNUM_PROCESSORS];
    uint32_t started;
    _Atomic uint32_t switch_boundaries[portNUM_PROCESSORS];
    _Atomic uint32_t tick_us[portNUM_PROCESSORS];
    _Atomic uint32_t probe_cycles[portNUM_PROCESSORS];
    _Atomic uint32_t probe_reads[portNUM_PROCESSORS];
    starter_script_profile_report_t recent;
    bool trace_active;
    unsigned trace_core;
    uint32_t trace_armed, trace_segment_at;
    TaskHandle_t trace_task;
    starter_script_switch_trace_t switch_trace;
} starter_script_profile_slot_t;

static DRAM_ATTR starter_script_profile_slot_t s_profile_slots[STARTER_SCRIPT_PROFILE_SLOTS];

/* Published media/network/UI workers and kernel idle tasks persist until reset.
 * Dynamic SDK workers deliberately retain only a frame-local opaque handle. */
static const char *const s_known_names[]={
    "board_audio_tx","board_audio_rx","rtc_audio_tx","board_mjpeg",
    "rtc_thread","LVGL","wifi","tiT","IDLE0","IDLE1"
};
static TaskHandle_t s_known_handles[sizeof(s_known_names)/sizeof(*s_known_names)];
static bool s_known_ready;

static starter_script_profile_slot_t *IRAM_ATTR find_profile_slot(TaskHandle_t task)
{
    if (!task) return NULL;
    for (unsigned i=0;i<STARTER_SCRIPT_PROFILE_SLOTS;++i) {
        if (atomic_load_explicit(&s_profile_slots[i].owner,memory_order_acquire)==task)
            return &s_profile_slots[i];
    }
    return NULL;
}

static void IRAM_ATTR trace_switch(starter_script_profile_slot_t *slot,TaskHandle_t before,
                                   TaskHandle_t after,TaskHandle_t owner,
                                   uint32_t switched_out,uint32_t switched_in)
{
    if (before==after) return;
    if (slot->trace_task && slot->trace_task==before) {
        const uint32_t elapsed=switched_out-slot->trace_segment_at;
        if (elapsed>slot->switch_trace.longest.span_us) {
            slot->switch_trace.longest.at_us=slot->trace_segment_at-slot->trace_armed;
            slot->switch_trace.longest.span_us=elapsed;
            slot->switch_trace.longest.handle=(uintptr_t)slot->trace_task;
        }
        if (slot->switch_trace.count<STARTER_SCRIPT_SWITCH_SLOTS) {
            starter_script_switch_span_t *span=&slot->switch_trace.span[slot->switch_trace.count++];
            span->at_us=slot->trace_segment_at-slot->trace_armed;
            span->span_us=elapsed;
            span->handle=(uintptr_t)slot->trace_task;
        } else {
            ++slot->switch_trace.overflow;
            slot->switch_trace.overflow_us+=elapsed;
        }
    }
    slot->trace_task=after!=owner?after:NULL;
    slot->trace_segment_at=switched_in;
}

static BaseType_t IRAM_ATTR measure_kernel_tick(BaseType_t (*increment)(void))
{
    if (!xPortInIsrContext()) return increment();
    const unsigned core=esp_cpu_get_core_id();
    starter_script_profile_slot_t *slot=find_profile_slot(pxCurrentTCBs[core]);
    if (!slot) return increment();
    const uint32_t started=(uint32_t)esp_timer_get_time();
    const BaseType_t result=increment();
    const uint32_t elapsed=(uint32_t)esp_timer_get_time()-started;
    atomic_store_explicit(&slot->tick_us[core],
        atomic_load_explicit(&slot->tick_us[core],memory_order_relaxed)+elapsed,memory_order_relaxed);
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
    TaskHandle_t owners[STARTER_SCRIPT_PROFILE_SLOTS];
    bool any_active=false;
    for (unsigned i=0;i<STARTER_SCRIPT_PROFILE_SLOTS;++i) {
        owners[i]=atomic_load_explicit(&s_profile_slots[i].owner,memory_order_acquire);
        if (owners[i]) any_active=true;
    }
    if (!any_active) {
        __real_vTaskSwitchContext();
        return;
    }
    const unsigned cpu=esp_cpu_get_core_id();
    TaskHandle_t before=pxCurrentTCBs[cpu];
    bool need_outgoing=false;
    for (unsigned i=0;i<STARTER_SCRIPT_PROFILE_SLOTS;++i) {
        if (!owners[i]) continue;
        if (before==owners[i] || (s_profile_slots[i].trace_active && s_profile_slots[i].trace_core==cpu))
            need_outgoing=true;
    }
    const uint32_t outgoing=need_outgoing?(uint32_t)esp_timer_get_time():0;
    for (unsigned i=0;i<STARTER_SCRIPT_PROFILE_SLOTS;++i) {
        if (!owners[i] || before!=owners[i]) continue;
        starter_script_profile_slot_t *slot=&s_profile_slots[i];
        uint32_t sum=atomic_load_explicit(&slot->run_us[cpu],memory_order_relaxed);
        sum+=outgoing-slot->since[cpu];
        atomic_store_explicit(&slot->run_us[cpu],sum,memory_order_release);
        uint32_t count=atomic_load_explicit(&slot->switch_boundaries[cpu],memory_order_relaxed);
        atomic_store_explicit(&slot->switch_boundaries[cpu],count+1,memory_order_relaxed);
    }
    __real_vTaskSwitchContext();
    TaskHandle_t after=pxCurrentTCBs[cpu];
    bool need_incoming=false;
    for (unsigned i=0;i<STARTER_SCRIPT_PROFILE_SLOTS;++i) {
        if (!owners[i]) continue;
        if (after==owners[i] ||
            (s_profile_slots[i].trace_active && s_profile_slots[i].trace_core==cpu && before!=after))
            need_incoming=true;
    }
    if (need_incoming) {
        const uint32_t incoming=(uint32_t)esp_timer_get_time();
        for (unsigned i=0;i<STARTER_SCRIPT_PROFILE_SLOTS;++i) {
            if (!owners[i]) continue;
            starter_script_profile_slot_t *slot=&s_profile_slots[i];
            if (after==owners[i]) slot->since[cpu]=incoming;
            if (slot->trace_active && slot->trace_core==cpu && before!=after)
                trace_switch(slot,before,after,owners[i],outgoing,incoming);
        }
    }
}

bool starter_script_profile_begin(void)
{
    TaskHandle_t current=xTaskGetCurrentTaskHandle();
    if (!current) return false;
    UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    if (find_profile_slot(current)) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
        return false;
    }
    starter_script_profile_slot_t *claimed=NULL;
    for (unsigned i=0;i<STARTER_SCRIPT_PROFILE_SLOTS;++i) {
        TaskHandle_t unowned=NULL;
        if (atomic_compare_exchange_strong_explicit(&s_profile_slots[i].owner,&unowned,current,
                                                    memory_order_acq_rel,memory_order_relaxed)) {
            claimed=&s_profile_slots[i];
            break;
        }
    }
    if (!claimed) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
        return false;
    }
    const unsigned cpu=esp_cpu_get_core_id();
    for (unsigned i=0;i<portNUM_PROCESSORS;++i) {
        atomic_store_explicit(&claimed->run_us[i],0,memory_order_relaxed);
        atomic_store_explicit(&claimed->switch_boundaries[i],0,memory_order_relaxed);
        atomic_store_explicit(&claimed->tick_us[i],0,memory_order_relaxed);
        atomic_store_explicit(&claimed->probe_cycles[i],0,memory_order_relaxed);
        atomic_store_explicit(&claimed->probe_reads[i],0,memory_order_relaxed);
    }
    claimed->recent=(starter_script_profile_report_t){0};
    claimed->trace_active=false;
    claimed->trace_core=cpu;
    claimed->trace_task=NULL;
    claimed->started=claimed->since[cpu]=(uint32_t)esp_timer_get_time();
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
    return true;
}

uint64_t starter_script_profile_us(void *unused)
{
    (void)unused;
    UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    const uint32_t started=esp_cpu_get_cycle_count();
    const unsigned cpu=esp_cpu_get_core_id();
    starter_script_profile_slot_t *slot=find_profile_slot(pxCurrentTCBs[cpu]);
    if (!slot) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
        return UINT64_MAX;
    }
    const uint32_t now=(uint32_t)esp_timer_get_time();
    starter_script_profile_report_t report={.residency_us=now-slot->since[cpu]};
    for (unsigned i=0;i<portNUM_PROCESSORS;++i) {
        report.residency_us+=atomic_load_explicit(&slot->run_us[i],memory_order_acquire);
        report.tick_us+=atomic_load_explicit(&slot->tick_us[i],memory_order_relaxed);
        report.probe_cycles+=atomic_load_explicit(&slot->probe_cycles[i],memory_order_relaxed);
        report.probe_reads+=atomic_load_explicit(&slot->probe_reads[i],memory_order_relaxed);
        report.switch_boundaries+=atomic_load_explicit(&slot->switch_boundaries[i],memory_order_relaxed);
    }
    /* The complement includes switch work outside the tracked owner, not
     * just time spent executing other tasks. Unsampled tail time is excluded. */
    const uint32_t elapsed_us=now-slot->started;
    report.offcore_us=elapsed_us>=report.residency_us?elapsed_us-report.residency_us:0;
    /* Only completed probes precede this residency stamp. */
    const uint32_t count=atomic_load_explicit(&slot->probe_reads[cpu],memory_order_relaxed);
    atomic_store_explicit(&slot->probe_reads[cpu],count+1,memory_order_relaxed);
    slot->recent=report;
    uint32_t excluded=report.tick_us;
#ifndef CONFIG_PM_ENABLE
    excluded+=report.probe_cycles/CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
#endif
    const uint32_t elapsed=esp_cpu_get_cycle_count()-started;
    atomic_store_explicit(&slot->probe_cycles[cpu],
        atomic_load_explicit(&slot->probe_cycles[cpu],memory_order_relaxed)+elapsed,memory_order_relaxed);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
    return report.residency_us>excluded?report.residency_us-excluded:0;
}

starter_script_profile_report_t starter_script_profile_report(void)
{
    starter_script_profile_slot_t *slot=find_profile_slot(xTaskGetCurrentTaskHandle());
    return slot?slot->recent:(starter_script_profile_report_t){0};
}

void starter_script_profile_end(void)
{
    UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    starter_script_profile_slot_t *slot=find_profile_slot(pxCurrentTCBs[esp_cpu_get_core_id()]);
    if (slot) {
        slot->trace_active=false;
        slot->trace_task=NULL;
        atomic_store_explicit(&slot->owner,NULL,memory_order_release);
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
    const unsigned cpu=esp_cpu_get_core_id();
    starter_script_profile_slot_t *slot=find_profile_slot(pxCurrentTCBs[cpu]);
    if (slot) {
        slot->switch_trace=(starter_script_switch_trace_t){.core=cpu};
        slot->trace_core=cpu;
        slot->trace_task=NULL;
        slot->trace_armed=(uint32_t)esp_timer_get_time();
        slot->trace_active=true;
    }
    portCLEAR_INTERRUPT_MASK_FROM_ISR(mask);
}

starter_script_switch_trace_t starter_script_profile_trace_snapshot(void)
{
    starter_script_switch_trace_t trace={0};
    const UBaseType_t mask=portSET_INTERRUPT_MASK_FROM_ISR();
    const unsigned cpu=esp_cpu_get_core_id();
    starter_script_profile_slot_t *slot=find_profile_slot(pxCurrentTCBs[cpu]);
    if (slot && slot->trace_active) {
        slot->trace_active=false;
        slot->switch_trace.window_us=(uint32_t)esp_timer_get_time()-slot->trace_armed;
        trace=slot->switch_trace;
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
