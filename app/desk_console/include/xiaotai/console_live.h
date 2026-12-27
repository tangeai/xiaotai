// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* [glue] L1 app/desk_console production console application descriptor
 * provider. Wraps live_commands execution entry, filling *out by value before
 * xiaotai_framework_start(). Returns XIAOTAI_ERR_INVALID_ARG on NULL out;
 * errors leave *out untouched. */
xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *out);

#ifdef __cplusplus
}
#endif
