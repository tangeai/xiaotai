#ifndef APP_VIDEO_H
#define APP_VIDEO_H

#include <stddef.h>
#include <stdint.h>

#define APP_VIDEO_WIDTH 720u
#define APP_VIDEO_HEIGHT 512u
#define APP_VIDEO_STRIDE (APP_VIDEO_WIDTH * 4u)
#define APP_VIDEO_BYTES (APP_VIDEO_STRIDE * APP_VIDEO_HEIGHT)
#define APP_VIDEO_MAX_JPEG (256u * 1024u)
#define APP_VIDEO_MAX_INPUT_SIDE 640u
#define APP_VIDEO_MAX_FPS 15u

typedef enum {
    APP_VIDEO_FIT_CONTAIN = 0,
    APP_VIDEO_FIT_COVER = 1
} AppVideoFit;

typedef struct {
    uint64_t sequence, epoch, generation;
    uint64_t received_ms, decoded_ms;
    uint32_t timestamp_ms;
    unsigned source_width, source_height; /* Original JPEG dimensions. */
    unsigned rotation_cw; /* Applied before fitting into the canvas. */
    AppVideoFit fit;
    unsigned crop_x, crop_y, crop_width, crop_height; /* Rotated source coordinates. */
    unsigned x, y, width, height; /* Aspect-preserving content in the video viewport. */
    int business, valid;
} AppVideoFrameInfo;

typedef struct {
    uint64_t submitted, replaced, decoded, published, malformed, oversized;
    uint64_t stale, expired, decode_errors, resets;
    unsigned queue_depth, queue_highwater, queue_wait_max_ms;
    uint64_t queue_late_drops; /* Included in expired. Maximum wait counts frames sent to decode. */
    uint64_t decode_attempts, decode_us_total, decode_us_max;
    uint64_t fit_frames, fit_us_total, fit_us_max;
    uint64_t rga_frames, rga_failures; /* Work completed/failed, including later stale frames. */
    int rga_backend; /* Last fit in the current session: 0 CPU, 1 RGA. */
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
 * before freeing the three fixed canvases. No LVGL/TiRTC/framebuffer dependency. */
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

/* SDK callback: caller has already checked media==TIRTC_VIDEO_JPEG (65).
 * One complete JPEG only (not multipart/RTP); data remains caller-owned.
 * Returns 0 accepted, -EAGAIN busy, -ESTALE wrong session, or another negative
 * errno. Copies the payload outside the metadata lock. Up to three complete
 * JPEGs await paced decode; overload replaces the oldest waiting JPEG.
 * The first frame needs no prefill. At 15 fps the queue age limit is 220 ms. */
int app_video_submit(int business, uint64_t generation, uint32_t timestamp_ms,
                     const void *jpeg, size_t length);

/* UI thread: call at a bounded cadence; all LVGL calls remain on that thread.
 * Returns 1 for a newer canvas (including reset's black invalid canvas), 0 if
 * unchanged, or negative errno. Buffers/pointers are never shared with LVGL.
 * Published pixels are pinned only for this call and copied outside the mailbox
 * lock. A concurrent reset yields an invalid black canvas with sequence 0, so
 * the next poll can obtain the new session's latest frame.
 * Output is byte-order B,G,R,255, exactly APP_VIDEO_BYTES, aspect-preserving
 * fitting. Retain info.sequence and pass it as after_sequence next time. */
int app_video_copy_latest(void *bgra, size_t capacity, uint64_t after_sequence,
                          AppVideoFrameInfo *info);
int app_video_stats(AppVideoStats *out);

#endif
