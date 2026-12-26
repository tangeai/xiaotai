// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_assembly.h"
#include "xiaotai/ui_surface.h"
int app_ui_start(const xiaotai_ui_surface_t *surface, const xiaotai_live_display_t *input);
unsigned app_ui_tick(void);
void app_ui_stop(void);
