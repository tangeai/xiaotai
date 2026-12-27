// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* [glue] Export L4a generation-scoped media frame pump callbacks into *out by
 * value before xiaotai_framework_start(), without exposing raw sessions or
 * bridge handles. Returns XIAOTAI_ERR_INVALID_ARG on NULL out; errors leave
 * *out untouched. */
xiaotai_err_t xiaotai_net_live_pump_get(xiaotai_live_pump_t *out);

#ifdef __cplusplus
}
#endif
