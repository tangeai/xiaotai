// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/connectivity.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/entry.h"

#ifdef __cplusplus
extern "C" {
#endif

const XtConnectivity *xt_service_wifi(void);
const xiaotai_module_t *xt_service_module(void);
int xt_service_start(const xiaotai_entry_options_t *options, const char *url, size_t max_video_bytes);
int xt_service_enable_station(const xiaotai_entry_options_t *options);
uint32_t xt_service_poll(bool online, bool active);
void xt_service_quiesce(void);
void xt_service_reset(void);
/* A nonzero status requires process exit before any device teardown. */
int xt_service_stop(void);

#ifdef __cplusplus
}
#endif
