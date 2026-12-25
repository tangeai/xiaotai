// SPDX-License-Identifier: MIT
#pragma once
#include "companion_ui.h"
#include "xiaotai/ui_memory.h"
int ui_platform_open(const xiaotai_ui_surface_t *surface, const xiaotai_live_display_t *input);
void ui_platform_close(void);
const char *ui_platform_error(void);
#define ui_platform_millis xiaotai_live_millis
