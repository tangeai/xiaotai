// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "xiaotai/port/os.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One owner, one returning task. The owner serializes both calls, owns the
 * slot (initially NULL) and requests cancellation via its own protocol.
 * Never wait for the current task or destroy/reuse the payload on timeout. */
typedef struct xiaotai_task_scope xiaotai_task_scope_t;

/* [worker/init] Allocates aligned INTERNAL storage. The worker can run before
 * start returns. Entry must return normally without calling task_exit. Follow
 * the port task_create lifetime for name and keep arg alive through successful
 * wait. NULL slot/config/name/entry: INVALID_ARG, occupied slot: INVALID_STATE.
 * Allocation failure: NO_MEM. Other port errors propagate. Errors leave the
 * slot unchanged and no live worker. */
xiaotai_err_t xiaotai_scope_start(xiaotai_task_scope_t **slot, const xiaotai_task_config_t *config);

/* [owner] Poll with zero. [worker/shutdown] Finite waits in milliseconds,
 * rounded to OS ticks. NULL slot or WAIT_FOREVER: INVALID_ARG. Empty slot:
 * OK. TIMEOUT retains ownership for a later retry. Success clears *slot and
 * publishes the worker's final payload accesses; OS stack reclamation may
 * still be pending. No task ID is used after creation. */
xiaotai_err_t xiaotai_scope_wait(xiaotai_task_scope_t **slot, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
