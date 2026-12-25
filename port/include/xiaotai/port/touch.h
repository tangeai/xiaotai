// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_TOUCH_API_VERSION_MAJOR 1U
#define XIAOTAI_TOUCH_API_VERSION_MINOR 0U
#define XIAOTAI_TOUCH_API_VERSION_PATCH 0U
#define XIAOTAI_TOUCH_SINGLE 1U

/* Independent, system-managed input. limit is the endpoint count.
 * Single consumer per endpoint, no display handle or allocation required.
 * Poll copies one sample in native panel pixels (origin at top left).
 * No sample returns TIMEOUT immediately. On error output is unchanged.
 * Caller initializes struct_size. NULL is INVALID_ARG, short is INVALID_SIZE,
 * endpoint >= limit is NOT_FOUND. */
typedef struct {
    uint32_t struct_size;
    uint32_t x, y;
    uint32_t pressed, more; /* 0 or 1. more hints another poll may succeed. */
} xiaotai_touch_sample_t;

typedef struct {
    xiaotai_err_t (*poll)(uint32_t endpoint, xiaotai_touch_sample_t *out);
} xiaotai_touch_ops_t;

#ifdef __cplusplus
}
#endif
