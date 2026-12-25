// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/monitor_view.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One owner. A generation remains reserved until the worker returns its
 * last camera frame, powers down the sensor and closes the model. */
int xt_vision_init(void);
int xt_vision_begin(uint32_t generation);
void xt_vision_end(uint32_t generation);
bool xt_vision_idle(void);
bool xt_vision_read(uint32_t generation,VisionMonitorSnapshot *snapshot);
void xt_vision_shutdown(void);

#ifdef __cplusplus
}
#endif
