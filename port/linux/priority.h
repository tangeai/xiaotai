// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/worker.h"
#include <errno.h>
#include <sys/resource.h>

/* Keep the requested logical value even when the OS clamps a promotion. */
extern __thread unsigned xt_linux_priority;

/* Linux nice values are per thread. Keep the normal time-sharing policy:
 * denying a promotion must never prevent a media worker from starting.
 * Common KV/AT tasks request 1/2, network and framework tasks 4/5/8. */
static inline int xt_linux_nice(unsigned priority)
{
    if (priority >= XT_WORKER_HIGHEST) return -6;
    if (priority >= XT_WORKER_HIGH) return -3;
    return priority <= 2 ? 8 : 0;
}

static inline int xt_linux_prioritize(unsigned priority)
{
    int target = xt_linux_nice(priority);
    int saved = errno;
    errno = 0;
    int current = getpriority(PRIO_PROCESS, 0);
    int rc = 0;
    if (errno || (current != target && !(target > 0 && current > target))) {
        rc = setpriority(PRIO_PROCESS, 0, target);
    }
    errno = saved;
    return rc;
}
