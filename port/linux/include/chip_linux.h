// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Private to the Linux provider and generated board, like bus_host.h.
 * Upper layers receive the query function through the assembly context. */
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

#ifdef __cplusplus
}
#endif
