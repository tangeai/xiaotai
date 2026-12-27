// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_types.h"

/* Private to the composition root. The rendering task owns one zero-initialized
 * binding. Stop after quiescing the renderer, including on later startup failure. */
typedef struct {
    bool installed;
} live_surface_t;

xiaotai_err_t live_surface_start(live_surface_t *binding);
void live_surface_stop(live_surface_t *binding);
