// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/board_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Optional panel with a queue of native touch reports. */
void xt_hal_panel_close(void);
int xt_hal_panel_more(void);
const char *xt_hal_panel_error(void);

#ifdef __cplusplus
}
#endif
