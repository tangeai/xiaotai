#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t residency_us, tick_us, probe_cycles, probe_reads;
    uint32_t offcore_us, switch_boundaries;
} starter_script_profile_report_t;

enum { STARTER_SCRIPT_PROFILE_SLOTS=2 };

bool starter_script_profile_begin(void);
uint64_t starter_script_profile_us(void *unused);
starter_script_profile_report_t starter_script_profile_report(void);
void starter_script_profile_end(void);

/* Selected-timestamp intervals on the profiled worker's core, relative to arming.
 * A task handle is captured as an opaque value; its TCB is never read. */
enum { STARTER_SCRIPT_SWITCH_SLOTS=10 };
typedef struct {
    uint32_t at_us, span_us;
    uintptr_t handle;
} starter_script_switch_span_t;
typedef struct {
    uint32_t window_us, overflow, overflow_us;
    unsigned core, count;
    starter_script_switch_span_t longest;
    starter_script_switch_span_t span[STARTER_SCRIPT_SWITCH_SLOTS];
} starter_script_switch_trace_t;

void starter_script_profile_trace_prime(void);
void starter_script_profile_trace_start(void);
starter_script_switch_trace_t starter_script_profile_trace_snapshot(void);
const char *starter_script_profile_task_label(uintptr_t handle);
