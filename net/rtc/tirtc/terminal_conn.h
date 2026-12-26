// SPDX-License-Identifier: MIT
#pragma once

#include "tirtc_runtime.h"
#include "xiaotai_product_config.h"

/* Private to the transport. The connection owner checks the generation,
 * standby state and route under its lock. Each successful borrow pins the
 * handle until release, including when the SDK operation returns an error. */
tirtc_conn_t xt_conn_acquire(demo_tirtc_owner_e owner, uint32_t generation);
void xt_conn_release(tirtc_conn_t handle);
#if XIAOTAI_ENABLE_VIDEO_CALL || XIAOTAI_ENABLE_LIVE_VIEW
tirtc_conn_t xt_conn_acquire_video(demo_tirtc_owner_e owner, uint32_t generation);
#endif
