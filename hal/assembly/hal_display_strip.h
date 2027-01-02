// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include "xiaotai/hal.h"

/* Private to the display engine. Open, release and present are serialized.
 * A provider lives with its display. A loan ends at present or on detachment
 * by a timed-out accelerator, which consumes the allocation. */
typedef struct {
    uint8_t **data;
    size_t *capacity;
} hal_display_strip_t;

typedef struct hal_display_strip_provider {
    /* Stable original. Board views copy the non-null (self, present) pair
     * and may override descriptor fields. Only the provider can unregister. */
    const xiaotai_display_t *display;
    xiaotai_err_t (*acquire)(void *self, size_t bytes, hal_display_strip_t *out);
    /* Optional packed native RGB565 loan. Success fences every older
     * display job. Submit once through display->present with the same
     * area and pointer. A failed transform needs no display submission. */
    xiaotai_err_t (*acquire_video)(void *self, const xiaotai_rect_t *area, hal_display_strip_t *out);
    struct hal_display_strip_provider *next;
} hal_display_strip_provider_t;

void hal_display_strip_register(hal_display_strip_provider_t *provider);
void hal_display_strip_unregister(hal_display_strip_provider_t *provider);
xiaotai_err_t hal_display_strip_acquire(const xiaotai_display_t *display, size_t bytes, hal_display_strip_t *out);

#ifdef XIAOTAI_HAL_LIVE_TEST
void xiaotai_hal_live_test_stop(void);
#endif
