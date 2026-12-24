// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/surface.h"
int ui_platform_open(void);
void ui_platform_close(void);
const char *ui_platform_error(void);
#define ui_platform_brightness xt_surface_brightness
#define ui_platform_millis xt_surface_millis
