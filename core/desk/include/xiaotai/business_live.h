// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* [glue] Single-shot assembly injection of L4a network snapshot and media
 * frame pump callbacks into L2 before xiaotai_framework_start(). Copies
 * snapshot and *pump by value without retaining caller pointers. Returns
 * XIAOTAI_ERR_INVALID_ARG on NULL snapshot, NULL pump or NULL pump callbacks;
 * XIAOTAI_ERR_INVALID_STATE on repeat install or after framework startup. */
xiaotai_err_t xiaotai_live_business_install(xiaotai_live_snapshot_fn snapshot,
                                            const xiaotai_live_pump_t *pump);

/* Optional L2 provider. [glue] Bind with the media provider in
 * xiaotai/media_live.h.
 * [renderer] Invoke through the installed generation callback. */
xiaotai_err_t xiaotai_live_business_video_generation(
    uint64_t revision, bool view, uint64_t business_generation, uint64_t *out);

#ifdef __cplusplus
}
#endif
