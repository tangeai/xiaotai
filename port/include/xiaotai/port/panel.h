// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/display.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Endpoint 0, optional XRGB8888 region format. Single rendering task.
 * Payloads remain borrowed until wait or cancel returns success. */
#define XT_FORMAT_XRGB8888 0x80000002u
const xiaotai_display_ops_t *xiaotai_port_display(void);
int xt_panel_brightness(int percent);
int xt_panel_touch(int *x, int *y, int *pressed, int *more);
const char *xt_panel_error(void);

#ifdef __cplusplus
}
#endif
