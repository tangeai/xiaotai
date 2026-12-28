// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/net_api_live.h"

#ifdef __cplusplus
extern "C" {
#endif

/* [glue] Optional, once before startup. Copy all four service callbacks
 * by value. Keep providers callable until reset. NULL or incomplete table:
 * INVALID_ARG. Repeat or late binding: INVALID_STATE. Errors preserve the
 * previous selection. Local action validation and events stay with L2. */
xiaotai_err_t xiaotai_live_station_bind(const xiaotai_station_service_t *service);

/* [glue] Read after startup returns, before reset. OK indicates success. */
xiaotai_err_t xiaotai_live_start_last_error(void);

/* [glue] After stopping the foreground loop and resetting the framework,
 * release the session and borrowed startup bindings, also on failed start. */
void xiaotai_live_start_reset(void);

#ifdef __cplusplus
}
#endif
