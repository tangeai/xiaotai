// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/video_view.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t submitted, replaced, decoded, published, malformed, oversized;
    uint64_t stale, expired, decode_errors, resets;
    unsigned queue_depth, queue_highwater, queue_wait_max_ms;
    uint64_t queue_late_drops; /* Included in expired. Maximum wait counts frames sent to decode. */
    uint64_t decode_attempts, decode_us_total, decode_us_max;
    uint64_t fit_frames, fit_us_total, fit_us_max;
    uint64_t accelerated_frames, accelerated_failures; /* Work completed/failed, including later stale frames. */
    int accelerated_backend; /* Last fit in the current session: 0 CPU, 1 hardware. */
    /* Calls include busy/invalid/stale nonempty input. Milliseconds are the low
     * 32 bits of CLOCK_MONOTONIC; subtract as uint32_t. Arrival/gap restart at
     * reset; counters/timing totals restart at init. No frame contents logged. */
    uint32_t input_calls, input_last_ms32, input_gap_max_ms;
    /* Session arrival gaps: <=80, <=150, <=300, <=1000, >1000 ms. Last source
     * timestamp/length describe input, not the rendered frame. Numeric only. */
    uint32_t input_gap_histogram[5];
    uint32_t input_session_calls, input_last_timestamp_ms, input_last_length;
    unsigned busy_dropped, fps;
    int running, active;
    AppVideoFrameInfo latest;
} AppVideoStats;

/* Call once from product startup, stop only after SDK callbacks are quiescent.
 * fps=0 selects 8; 1..15 limits decode work. These lifecycle calls are serialized
 * by the product control thread. stop waits for outstanding copy_latest readers
 * before freeing the three fixed canvases.  */
int app_video_init(unsigned fps);
void app_video_stop(void);

/* Control thread: reset clears the published canvas, increments lifecycle epoch,
 * and invalidates any in-flight decode. Positive business+generation arms that
 * exact session; (0,0) disarms. Never call reset for every received frame.
 * flush only disarms the matching session, so a late old flush is harmless. */
int app_video_reset(int business, uint64_t generation);
/* Clockwise rotation of source pixels: 0,90,180,270 only. Caller selects the
 * per-business policy (VOIP 90, CALL 0); module has no SDK enum dependency.
 * reset() is the compatible zero-rotation wrapper. Rotation changes are a new
 * lifecycle epoch and clear pending/published frames, even at the same gen. */
int app_video_reset_rotated(int business, uint64_t generation, unsigned cw_degrees);
/* Explicit presentation policy: contain retains the whole image with bars;
 * cover crops the rotated source centrally and fills the physical canvas.
 * Both preserve aspect ratio. Legacy reset/reset_rotated select contain. */
int app_video_reset_fitted(int business, uint64_t generation, unsigned cw_degrees,
                           AppVideoFit fit);
void app_video_flush(int business, uint64_t generation);

int app_video_stats(AppVideoStats *out);

#ifdef __cplusplus
}
#endif
