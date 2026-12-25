// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/display.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Endpoint 0, optional XRGB8888 region format. Single rendering task.
 * Payloads remain borrowed until wait or cancel returns success. */
#define XT_FORMAT_XRGB8888 0x80000002u
/* Brightness is 0..100. A successful non-blocking touch poll copies a
 * point in panel pixels, its pressed state and a hint to poll again.
 * Both operations return zero or a negative error. The last diagnostic
 * is owned by the port and may change on the next call. */
int xt_panel_brightness(int percent);
int xt_panel_touch(int *x, int *y, int *pressed, int *more);
const char *xt_panel_error(void);

#ifdef __cplusplus
}
#endif
