// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Optional joinable workers for devices that repeatedly open and release
 * codecs. A single controller owns the handle. The entry must return before
 * its queues, input buffers or device are released. */
typedef struct xt_worker xt_worker_t;
/* Values use the same order as xiaotai_task_config_t.priority. The port
 * maps the classes to its scheduler. Promotion is best effort when limited
 * by the process's privileges. No hard real-time deadline is implied. */
typedef enum {
    XT_WORKER_BACKGROUND = 1,
    XT_WORKER_NORMAL = 5,
    XT_WORKER_HIGH = 10,
    XT_WORKER_HIGHEST = 15,
} xt_worker_priority_t;
/* Start requires a NULL handle. Stack is in bytes, zero selects the
 * default. On failure return a negative errno and leave the handle NULL.
 * The controller signals stop before join, which waits and clears the handle. */
int xt_worker_start(xt_worker_t **out, void (*entry)(void *), void *arg, size_t stack,
                    xt_worker_priority_t priority);
void xt_worker_join(xt_worker_t **worker);

#ifdef __cplusplus
}
#endif
