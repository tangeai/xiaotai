// SPDX-License-Identifier: MIT
/* Compile only. Inspect the unresolved port references before linking any SDK. */
#include "xiaotai/port/os.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/kv.h"

_Static_assert(sizeof(void *) == 4, "expected 32-bit target");
_Static_assert(sizeof(int64_t) == 8, "time width");
_Static_assert(_Alignof(xiaotai_task_t) == XIAOTAI_OS_ALIGN, "task alignment");
_Static_assert(_Alignof(xiaotai_queue_t) == XIAOTAI_OS_ALIGN, "queue alignment");

int64_t (*const probe_monotonic)(void) = xiaotai_time_us;
int64_t (*const probe_unix)(void) = xiaotai_clock_unix_ms;
xiaotai_err_t (*const probe_kv)(xiaotai_err_t *) = xiaotai_kv_init_boot;
