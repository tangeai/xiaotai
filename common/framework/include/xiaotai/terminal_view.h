// SPDX-License-Identifier: MIT
#pragma once
/* Public UI for native interfaces. Use the action ticket from the displayed
 * snapshot. Request storage is borrowed only until the call returns. */
#include "xiaotai/terminal_snapshot.h"
#include "xiaotai/terminal_endpoints.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XT_SNAPSHOT(result, name, args) result name args;
#define XT_INTENT(result, name, args) result name args;
XT_FOR_EACH_ENDPOINT(XT_SNAPSHOT, XT_INTENT)
#undef XT_INTENT
#undef XT_SNAPSHOT

#ifdef __cplusplus
}
#endif
