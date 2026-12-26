// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_assembly.h"
#include "xiaotai/media_control.h"

/* Budget the three output canvases independently of board geometry.
 * Compare by division so adversarial dimensions cannot overflow. */
static inline bool xt_canvas_supports(unsigned width, unsigned height)
{
    return width && height && width <= 2048U && height <= 2048U && width <= (1024U * 1024U) / height;
}

typedef enum { CANVAS_CONTAIN, CANVAS_COVER } CanvasFit;

typedef struct {
    uint64_t sequence, epoch, generation;
    uint64_t received_ms, decoded_ms;
    uint32_t timestamp_ms;
    unsigned source_width, source_height; /* Original JPEG dimensions. */
    unsigned rotation_cw; /* Applied before fitting into the canvas. */
    CanvasFit fit;
    unsigned crop_x, crop_y, crop_width, crop_height; /* Rotated source coordinates. */
    unsigned x, y, width, height; /* Aspect-preserving content in the video viewport. */
    int valid;
} AppVideoFrameInfo;

/* The network receiver uses the same byte budget as the queue. */
#define APP_VIDEO_MAX_JPEG (256u * 1024u)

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

/* Capacity is the panel bound. Only the renderer supplies picture geometry.
 * One lifecycle owner. Stop fences callers; BUSY retains the worker and all
 * storage and requires a retry before a subsequent generation can start. */
int xt_canvas_open(uint64_t generation, unsigned fps, unsigned max_width, unsigned max_height);
int xt_canvas_close(void);
int xt_canvas_stats(AppVideoStats *out);

#ifdef __cplusplus
}
#endif
