// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/display.h"
#include "xiaotai/port/touch.h"

#ifdef __cplusplus
extern "C" {
#endif

int xt_panel_brightness(int percent);
int xt_panel_touch(int *x, int *y, int *pressed, int *more);
void xt_panel_touch_close(void);
const char *xt_panel_error(void);

int xt_panel_open(unsigned width, unsigned height);
void xt_panel_close(void);
int xt_panel_present(unsigned x, unsigned y, unsigned width, unsigned height,
                     const void *xrgb);

#ifdef __cplusplus
}
#endif
