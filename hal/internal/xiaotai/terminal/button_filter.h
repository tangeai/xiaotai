// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t since_ms;
    int sample;
    bool valid;
} xiaotai_button_filter_t;

/* One zero-initialized instance per sampled input or chord group. A negative
 * sample is a failed read and invalidates the previous debounce interval. */
static inline bool xiaotai_button_settled(xiaotai_button_filter_t *filter, int sample,
                                          uint32_t now_ms, uint32_t interval_ms)
{
    if (sample < 0) {
        filter->valid = false;
        return false;
    }
    if (!filter->valid || filter->sample != sample) {
        filter->sample = sample;
        filter->since_ms = now_ms;
        filter->valid = true;
    }
    return now_ms - filter->since_ms >= interval_ms;
}

/* [ISR] One timestamp per independent falling-edge source. No callbacks. */
static inline bool xiaotai_button_edge(volatile uint32_t *last_ms, uint32_t now_ms,
                                       uint32_t interval_ms)
{
    if (now_ms - *last_ms < interval_ms) return false;
    *last_ms = now_ms;
    return true;
}
