#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t residency_us, tick_us, probe_cycles, probe_reads;
} starter_script_profile_report_t;

bool starter_script_profile_begin(void);
uint64_t starter_script_profile_us(void *unused);
starter_script_profile_report_t starter_script_profile_report(void);
void starter_script_profile_end(void);
