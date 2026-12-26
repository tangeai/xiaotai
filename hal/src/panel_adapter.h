// SPDX-License-Identifier: MIT
#pragma once
/* Internal live assembly only. Hardware drivers work with the independent
 * display and touch descriptors, never with page or renderer state. */
#include "xiaotai/board_ops.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/ui_surface.h"

/* Touch and display remain independently selectable standard HAL parts. */
int xt_hal_surface_open(const xiaotai_touch_t *touch, xiaotai_ui_surface_t *out);
void xt_hal_panel_close(void);
bool xt_hal_touch_pending(const xiaotai_touch_t *input);
xiaotai_err_t xt_hal_poll_touch(xiaotai_live_input_t *out);
/* Hardware service poll on the rendering task. May defer a failed request. */
void xt_hal_panel_sync(uint8_t percent, uint64_t now_ms);

/* Owned by the startup task. Return value-only descriptors, never a device. */
int xiaotai_live_surface_size(uint16_t *width, uint16_t *height);
int xiaotai_live_surface_open(xiaotai_ui_surface_t *out);
void xiaotai_live_surface_close(void);
