// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

/* Hook lifetime extends beyond drain. A late reprovision completion
 * must never clear the factory reset that superseded it. */
typedef enum { SYS_IDLE, SYS_REPROVISION, SYS_FACTORY_RESET } system_action_t;

static inline bool system_admit(system_action_t current, system_action_t request)
{
    /* Reset may supersede reprovision, never the reverse. */
    return request == SYS_FACTORY_RESET ? current != SYS_FACTORY_RESET :
           request == SYS_REPROVISION && current == SYS_IDLE;
}

static inline system_action_t system_finish(system_action_t current, system_action_t completed)
{
    return current == completed ? SYS_IDLE : current;
}

/* A passive listener may own RTC without an access reference. */
enum { LIVE_ACCESS = 1, LIVE_RTC = 2 };

/* The deadline can release ordinary drains, but never abandon a
 * rejection already on the wire. Convergence always wins. */
static inline bool system_wait(bool converged, bool expired, bool rejecting)
{
    return !converged && (!expired || rejecting);
}
