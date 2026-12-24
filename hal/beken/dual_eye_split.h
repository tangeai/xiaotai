// SPDX-License-Identifier: MIT
#pragma once
/* Pure C11 logical-to-physical rectangle splitter for horizontally paired
 * dual-panel displays (e.g. logical 320x160 split across left 160x160 and
 * right 160x160 physical panels). */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/hal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool active;
    uint16_t local_x;
    uint16_t local_y;
    uint16_t width;
    uint16_t height;
    uint32_t src_x_offset_px;
} xiaotai_dual_eye_slice_t;

typedef struct {
    xiaotai_dual_eye_slice_t left;
    xiaotai_dual_eye_slice_t right;
    uint32_t src_stride_bytes;
} xiaotai_dual_eye_split_t;

/* Split a logical RGB565 rectangle on a (2 * panel_w) x panel_h canvas into
 * left [0, panel_w) and right [panel_w, 2 * panel_w) local panel coordinates. */
xiaotai_err_t xiaotai_dual_eye_split_rect(uint16_t panel_w, uint16_t panel_h,
                                          const xiaotai_rect_t *area,
                                          xiaotai_dual_eye_split_t *out);

#ifdef __cplusplus
}
#endif
