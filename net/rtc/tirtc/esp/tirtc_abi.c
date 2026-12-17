// SPDX-License-Identifier: MIT
/* The TiRTC archive is built against one FreeRTOS and C library layout; the
 * build passes the sizes from the package's entry in net/rtc/sources.json
 * (copied from its official contract). A configuration that changes them fails
 * here, at compile time, instead of corrupting memory inside the archive. */
#include <stdalign.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

_Static_assert(sizeof(StaticSemaphore_t) == XIAOTAI_TIRTC_ABI_STATIC_SEMAPHORE,
               "TiRTC: StaticSemaphore_t differs from the archive; check the FreeRTOS settings");
_Static_assert(sizeof(StaticTask_t) == XIAOTAI_TIRTC_ABI_STATIC_TASK,
               "TiRTC: StaticTask_t differs from the archive; check the FreeRTOS settings");
_Static_assert(sizeof(TickType_t) == XIAOTAI_TIRTC_ABI_TICK, "TiRTC: TickType_t differs from the archive");
_Static_assert(sizeof(time_t) == XIAOTAI_TIRTC_ABI_TIME, "TiRTC: time_t differs from the archive");
_Static_assert(alignof(StaticSemaphore_t) == XIAOTAI_TIRTC_ABI_SEMAPHORE_ALIGNMENT,
               "TiRTC: StaticSemaphore_t alignment differs from the archive");
