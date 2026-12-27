// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>
#include "view_sizes.h"

/* Used only by the asset preparation worker, before the first frame.
 * The caller owns the destination. No file paths or storage handles
 * cross the view boundary. */
typedef enum {
    XT_VIEW_PHONE, XT_VIEW_WECHAT, XT_VIEW_FACE, XT_VIEW_FONT, XT_VIEW_DIGITS,
    XT_VIEW_PARTS
} xt_view_part_t;

typedef struct {
    int (*fill)(xt_view_part_t part, uint8_t *data, uint32_t size, void (*progress)(uint32_t));
    int invalid;
} xt_view_loader_t;

extern const xt_view_loader_t xt_view_loader;
