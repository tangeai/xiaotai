// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/board_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Input is selected separately from the display. A borrowed source must
 * live until the rendering task closes the surface. NULL means output only. */
typedef struct {
    void *self;
    int (*sample)(void *self, int *x, int *y, int *down, int *more);
} xt_hal_touch_t;

const xt_hal_touch_t *xt_hal_touch(size_t index);
struct xiaotai_ui_surface;
struct xiaotai_live_input;
int xt_hal_surface_open(const xt_hal_touch_t *touch, struct xiaotai_ui_surface *out);
xiaotai_err_t xt_hal_poll_touch(struct xiaotai_live_input *out);
void xt_hal_panel_close(void);
/* Hardware service poll on the rendering task. May defer a failed request. */
void xt_hal_panel_sync(uint8_t percent, uint64_t now_ms);
const char *xt_hal_panel_error(void);

#ifdef __cplusplus
}
#endif
