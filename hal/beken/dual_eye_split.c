// SPDX-License-Identifier: MIT
#include "dual_eye_split.h"

#include <string.h>

xiaotai_err_t xiaotai_dual_eye_split_rect(uint16_t panel_w, uint16_t panel_h,
                                          const xiaotai_rect_t *area,
                                          xiaotai_dual_eye_split_t *out)
{
    if (!area || !out || panel_w == 0U || panel_h == 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const uint32_t logical_w = (uint32_t)panel_w * 2U;
    const uint32_t logical_h = (uint32_t)panel_h;
    if (area->width == 0U || area->height == 0U ||
        (uint32_t)area->x + (uint32_t)area->width > logical_w ||
        (uint32_t)area->y + (uint32_t)area->height > logical_h) {
        return XIAOTAI_ERR_INVALID_ARG;
    }

    memset(out, 0, sizeof(*out));
    out->src_stride_bytes = (uint32_t)area->width * 2U;

    const uint32_t x0 = area->x;
    const uint32_t x1 = (uint32_t)area->x + (uint32_t)area->width;
    const uint32_t seam = panel_w;

    if (x0 < seam) {
        const uint32_t left_end = x1 < seam ? x1 : seam;
        out->left = (xiaotai_dual_eye_slice_t){
            .active = true,
            .local_x = (uint16_t)x0,
            .local_y = area->y,
            .width = (uint16_t)(left_end - x0),
            .height = area->height,
            .src_x_offset_px = 0U,
        };
    }

    if (x1 > seam) {
        const uint32_t right_start = x0 > seam ? x0 : seam;
        out->right = (xiaotai_dual_eye_slice_t){
            .active = true,
            .local_x = (uint16_t)(right_start - seam),
            .local_y = area->y,
            .width = (uint16_t)(x1 - right_start),
            .height = area->height,
            .src_x_offset_px = right_start - x0,
        };
    }

    return XIAOTAI_OK;
}
