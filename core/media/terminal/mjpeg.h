// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Exclusive packed YUYV buffer. Each pair of pixels shares its chroma.
 * Round neither the output width nor the centred origin to a single pixel. */
static inline bool xt_yuyv_square(uint8_t *raw, unsigned width, unsigned height, unsigned side)
{
    if (!raw || !side || (side & 1u) || side > width || side > height ||
        (width - side) % 4u || (height - side) % 2u ||
        width > (UINT32_MAX / 2u) / height) return false;
    if (width == side && height == side) return true;
    const uint32_t top = (height - side) / 2u;
    const uint32_t left = width - side;
    for (uint32_t row = 0; row < side; ++row) {
        memmove(raw + row * side * 2u, raw + (top + row) * width * 2u + left, side * 2u);
    }
    return true;
}

typedef struct {
    uint32_t next;
    unsigned remainder;
} xt_frame_rate_t;

/* All comparisons use monotonic milliseconds; intervals must be <2^31 ms. */
static inline void xt_frame_rate_reset(xt_frame_rate_t *rate, uint32_t now)
{
    rate->next = now;
    rate->remainder = 0U;
}

static inline bool xt_frame_rate_due(const xt_frame_rate_t *rate,
                                      uint32_t now)
{
    return (int32_t)(now - rate->next) >= 0;
}

/* Advance once per admitted frame. Fractional milliseconds produce the
 * exact frames-per-second cadence (83/83/84 for 12 FPS). A late worker never queues
 * catch-up frames: once a whole interval elapsed, restart its cadence at now.
 * Advancing before the deadline is harmless and does not consume a slot. */
static inline void xt_frame_rate_advance_at(xt_frame_rate_t *rate,
                                             uint32_t now, unsigned fps)
{
    unsigned fraction;
    uint32_t period;
    if (!fps || fps > 1000 || !xt_frame_rate_due(rate, now)) return;

    fraction = rate->remainder + 1000U % fps;
    period = 1000U / fps;
    if (fraction >= fps) {
        fraction -= fps;
        ++period;
    }
    if ((uint32_t)(now - rate->next) >= period) {
        rate->next = now;
        fraction = 1000U % fps;
        period = 1000U / fps;
    }
    rate->remainder = fraction;
    rate->next += period;
}

/* Transmit: tolerate a short stall while bounding the next burst. */
static inline void xt_frame_tx_advance(xt_frame_rate_t *rate, uint32_t now, unsigned fps)
{
    if (!fps || fps > 1000) return;
    xt_frame_rate_advance_at(rate, now, fps);
    const uint32_t earliest = now + 750U / fps;
    if ((int32_t)(earliest - rate->next) > 0) rate->next = earliest;
}
