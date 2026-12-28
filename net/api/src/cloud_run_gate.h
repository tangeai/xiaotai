// SPDX-License-Identifier: MIT
#pragma once
/* Context-free RTC callbacks pin one of two independent views of the same
 * run. Both use the global admission lock. Seal them serially, since the
 * run has one drain signal. No caller waits while holding the lock. */
#include "xiaotai/port/os.h"

#define CLOUD_RUN_BLOCKED (1U << 31)
typedef struct {
    struct CloudRtc *run;
    unsigned pins;
    xiaotai_signal_t *drained;
} CloudRunGate;

static inline void run_gate_publish(CloudRunGate *gate, xiaotai_critical_t *lock,
                                    struct CloudRtc *run, xiaotai_signal_t *drained)
{
    xiaotai_critical_enter(lock);
    *gate = (CloudRunGate){.run = run, .drained = drained};
    xiaotai_critical_exit(lock);
}

static inline struct CloudRtc *run_gate_pin(CloudRunGate *gate, xiaotai_critical_t *lock)
{
    struct CloudRtc *run = NULL;
    xiaotai_critical_enter(lock);
    if (!(gate->pins & CLOUD_RUN_BLOCKED)) {
        ++gate->pins;
        run = gate->run;
    }
    xiaotai_critical_exit(lock);
    return run;
}

static inline void run_gate_unpin(CloudRunGate *gate, xiaotai_critical_t *lock)
{
    xiaotai_critical_enter(lock);
    xiaotai_signal_t *signal = --gate->pins == CLOUD_RUN_BLOCKED ? gate->drained : NULL;
    xiaotai_critical_exit(lock);
    if (signal) xiaotai_signal_give(signal);
}

static inline void run_gate_seal(CloudRunGate *gate, xiaotai_critical_t *lock)
{
    xiaotai_critical_enter(lock);
    gate->pins |= CLOUD_RUN_BLOCKED;
    xiaotai_signal_t *signal = gate->pins == CLOUD_RUN_BLOCKED ? NULL : gate->drained;
    xiaotai_critical_exit(lock);
    if (signal) (void)xiaotai_signal_take(signal, XIAOTAI_WAIT_FOREVER);
    xiaotai_critical_enter(lock);
    gate->run = NULL;
    gate->drained = NULL;
    xiaotai_critical_exit(lock);
}
