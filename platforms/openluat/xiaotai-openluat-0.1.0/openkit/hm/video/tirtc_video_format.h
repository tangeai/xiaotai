#ifndef TIRTC_VIDEO_FORMAT_H
#define TIRTC_VIDEO_FORMAT_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifndef TIRTC_F9_AV_FOCUS
#define TIRTC_F9_AV_FOCUS 0
#endif

/* Restore the full VGA field of view and the previously verified CSPI
 * decimation path: complete YUYV pairs become QVGA without interpolation.
 * Explicit zero offsets avoid a cropped sensor window. */
#define TIRTC_VIDEO_SENSOR_W 640U
#define TIRTC_VIDEO_SENSOR_H 480U
#define TIRTC_VIDEO_SENSOR_X 0U
#define TIRTC_VIDEO_SENSOR_Y 0U
#define TIRTC_VIDEO_SCALE 1U
#define TIRTC_VIDEO_CAP_W 320U
#define TIRTC_VIDEO_CAP_H 240U
#define TIRTC_VIDEO_ENC_W 320U
#define TIRTC_VIDEO_ENC_H 240U
#define TIRTC_VIDEO_JPEG_QUALITY 50U
#define TIRTC_VIDEO_TARGET_FPS 15U
#define TIRTC_VIDEO_DUPLEX_FPS 12U

/* WeChat uses square JPEG frames independently of the capture DMA shape. */
#define TIRTC_F9_WX_NATIVE_CAPTURE_SIZE 240U
#ifndef TIRTC_F9_WX_SQUARE_SIZE
#define TIRTC_F9_WX_SQUARE_SIZE 192
#endif
#define TIRTC_F9_WX_TX_FPS 12
#define TIRTC_F9_WX_RX_FPS 8
/* The device-call sender controls its own cadence; older peers can send
 * JPEGs of a different size or rate on the same video stream. */
#define TIRTC_F9_DEVICE_TX_FPS 8
#define TIRTC_F9_WX_RX_PERIOD_MS (1000U / TIRTC_F9_WX_RX_FPS)
#define TIRTC_F9_WX_RX_EARLY_MS (TIRTC_F9_WX_RX_PERIOD_MS / 2U)
#define TIRTC_F9_WX_RX_MIN_INTERVAL_MS (TIRTC_F9_WX_RX_PERIOD_MS * 2U / 3U)
#define TIRTC_F9_WX_RX_OLD_MAX_MS ((3U * TIRTC_F9_WX_RX_PERIOD_MS + 1U) / 2U)
#define TIRTC_VIDEO_STRINGIFY_VALUE(value) #value
#define TIRTC_VIDEO_STRINGIFY(value) TIRTC_VIDEO_STRINGIFY_VALUE(value)
#define TIRTC_F9_WX_SQUARE_SIZE_STR TIRTC_VIDEO_STRINGIFY(TIRTC_F9_WX_SQUARE_SIZE)
#define TIRTC_F9_WX_TX_FPS_STR TIRTC_VIDEO_STRINGIFY(TIRTC_F9_WX_TX_FPS)
#define TIRTC_F9_WX_RX_FPS_STR TIRTC_VIDEO_STRINGIFY(TIRTC_F9_WX_RX_FPS)

#if TIRTC_VIDEO_SENSOR_W == 0U || TIRTC_VIDEO_SENSOR_H == 0U || \
    TIRTC_VIDEO_SENSOR_W + TIRTC_VIDEO_SENSOR_X > 640U || \
    TIRTC_VIDEO_SENSOR_H + TIRTC_VIDEO_SENSOR_Y > 480U || \
    TIRTC_VIDEO_SENSOR_X % 2U != 0U || TIRTC_VIDEO_SENSOR_Y % 2U != 0U
#error "The native sensor window must be even and remain inside VGA"
#endif
#if TIRTC_VIDEO_SCALE > 15U || \
    TIRTC_VIDEO_SENSOR_W % (TIRTC_VIDEO_SCALE + 1U) != 0U || \
    TIRTC_VIDEO_SENSOR_H % (TIRTC_VIDEO_SCALE + 1U) != 0U || \
    TIRTC_VIDEO_SENSOR_W / (TIRTC_VIDEO_SCALE + 1U) != TIRTC_VIDEO_CAP_W || \
    TIRTC_VIDEO_SENSOR_H / (TIRTC_VIDEO_SCALE + 1U) != TIRTC_VIDEO_CAP_H
#error "Sensor decimation must match the complete DMA frame"
#endif
/* Audited original F6D_A YUYV path: round (pixels/4000 + 1) up to a
 * multiple of four descriptors, clamp to 80, and transfer 7680 bytes each.
 * Several otherwise valid camera sizes do NOT match that DMA length. Fail
 * compilation instead of allowing an overrun or an incomplete last row. */
#define TIRTC_VIDEO_DMA_BLOCKS_RAW \
    (((TIRTC_VIDEO_CAP_W * TIRTC_VIDEO_CAP_H / 4000U + 1U) + 3U) & ~3U)
#define TIRTC_VIDEO_DMA_BLOCKS \
    (TIRTC_VIDEO_DMA_BLOCKS_RAW > 80U ? 80U : TIRTC_VIDEO_DMA_BLOCKS_RAW)
#define TIRTC_VIDEO_DMA_BYTES (TIRTC_VIDEO_DMA_BLOCKS * 7680U)
#if TIRTC_VIDEO_DMA_BYTES != TIRTC_VIDEO_CAP_W * TIRTC_VIDEO_CAP_H * 2U
#error "Original SDK DMA length must exactly match the raw frame"
#endif
#if TIRTC_VIDEO_ENC_W == 0U || TIRTC_VIDEO_ENC_H == 0U || \
    TIRTC_VIDEO_ENC_W > TIRTC_VIDEO_CAP_W || \
    TIRTC_VIDEO_ENC_H != TIRTC_VIDEO_CAP_H || \
    (TIRTC_VIDEO_CAP_W - TIRTC_VIDEO_ENC_W) % 4U != 0U || \
    TIRTC_VIDEO_ENC_W % 16U != 0U || TIRTC_VIDEO_ENC_H % 8U != 0U
#error "The YUYV window must preserve chroma pairs and complete JPEG MCUs"
#endif
#if TIRTC_F9_WX_SQUARE_SIZE == 0 || TIRTC_F9_WX_SQUARE_SIZE > TIRTC_VIDEO_CAP_W || \
    TIRTC_F9_WX_SQUARE_SIZE > TIRTC_VIDEO_CAP_H || \
    TIRTC_F9_WX_SQUARE_SIZE > TIRTC_F9_WX_NATIVE_CAPTURE_SIZE || \
    TIRTC_F9_WX_SQUARE_SIZE % 16U != 0U || \
    (TIRTC_VIDEO_CAP_W - TIRTC_F9_WX_SQUARE_SIZE) % 4U != 0U || \
    (TIRTC_F9_WX_NATIVE_CAPTURE_SIZE - TIRTC_F9_WX_SQUARE_SIZE) % 4U != 0U
#error "The WeChat crop must fit each capture size and preserve YUYV pairs and JPEG MCUs"
#endif

/* raw holds a complete CAP_W*CAP_H*2 frame and must stay exclusively leased
 * through preparation and JPEG encoding. DMA must not reuse it then.
 * Matching dimensions require no copying. For a narrower output, each row
 * starts at the centre crop's even pixel offset, preserving YUYV chroma pairs.
 * Pack ENC_W*ENC_H*2 bytes at the allocation start. Rows overlap, so copy
 * forward with memmove, never memcpy. */
static inline void tirtc_video_prepare_yuyv(uint8_t *raw)
{
#if TIRTC_VIDEO_ENC_W == TIRTC_VIDEO_CAP_W
    (void)raw;
    return;
#else
    const uint32_t source_stride = TIRTC_VIDEO_CAP_W * 2U;
    const uint32_t output_stride = TIRTC_VIDEO_ENC_W * 2U;
    const uint32_t left_bytes = TIRTC_VIDEO_CAP_W - TIRTC_VIDEO_ENC_W;
    uint32_t y;
    for (y = 0; y < TIRTC_VIDEO_ENC_H; ++y) {
        memmove(raw + y * output_stride,
                raw + y * source_stride + left_bytes,
                output_stride);
    }
#endif
}

/* Pack the centre crop inside an exclusive DMA lease. The source is either
 * the verified 240-square or the generic 320x240 capture. The hardware
 * encoder takes packed YUYV, so keep each crop row's chroma pairs together. */
static inline void tirtc_video_prepare_wx_square_yuyv(uint8_t *raw,
                                                    unsigned capture_w,
                                                    unsigned capture_h)
{
    if (capture_w == TIRTC_F9_WX_SQUARE_SIZE && capture_h == TIRTC_F9_WX_SQUARE_SIZE)
        return;
    const uint32_t source_stride = capture_w * 2U;
    const uint32_t output_stride = TIRTC_F9_WX_SQUARE_SIZE * 2U;
    const uint32_t top = (capture_h - TIRTC_F9_WX_SQUARE_SIZE) / 2U;
    const uint32_t left_bytes = capture_w - TIRTC_F9_WX_SQUARE_SIZE;

    for (uint32_t row = 0; row < TIRTC_F9_WX_SQUARE_SIZE; ++row)
        memmove(raw + row * output_stride,
                raw + (top + row) * source_stride + left_bytes,
                output_stride);
}

typedef struct {
    uint32_t next;
    unsigned remainder;
} tirtc_video_rate_t;

/* All comparisons use monotonic milliseconds; intervals must be <2^31 ms. */
static inline void tirtc_video_rate_reset(tirtc_video_rate_t *rate, uint32_t now)
{
    rate->next = now;
    rate->remainder = 0U;
}

static inline bool tirtc_video_rate_due(const tirtc_video_rate_t *rate,
                                      uint32_t now)
{
    return (int32_t)(now - rate->next) >= 0;
}

/* Advance once per admitted frame. Fractional milliseconds produce the
 * exact frames-per-second cadence (83/83/84 for 12 FPS). A late worker never queues
 * catch-up frames: once a whole interval elapsed, restart its cadence at now.
 * Advancing before the deadline is harmless and does not consume a slot. */
static inline void tirtc_video_rate_advance_at(tirtc_video_rate_t *rate,
                                             uint32_t now, unsigned fps)
{
    unsigned fraction;
    uint32_t period;
    if (!tirtc_video_rate_due(rate, now)) return;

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

/* Advance from the deadline for an early start. This absorbs source jitter
 * without adding receive slots or raising the sustained refresh target. */
static inline void tirtc_video_wx_rx_advance(tirtc_video_rate_t *rate, uint32_t now)
{
    const uint32_t admitted = tirtc_video_rate_due(rate, now) ? now : rate->next;
    tirtc_video_rate_advance_at(rate, admitted, TIRTC_F9_WX_RX_FPS);
}

/* Bound the spacing between decodes while allowing an already arrived
 * JPEG to use an otherwise idle codec ahead of its nominal 8 fps deadline. */
static inline bool tirtc_video_wx_rx_due(const tirtc_video_rate_t *rate,
                                        uint32_t now, uint32_t last_start)
{
    return now-last_start >= TIRTC_F9_WX_RX_MIN_INTERVAL_MS &&
           tirtc_video_rate_due(rate, now + TIRTC_F9_WX_RX_EARLY_MS);
}

/* Keep the 12 fps phase through short RX or audio holds. Do not use a long
 * stall as credit: successive admissions stay at least 3/4 period apart. */
static inline void tirtc_video_wx_tx_advance(tirtc_video_rate_t *rate,
                                            uint32_t now, unsigned fps)
{
    tirtc_video_rate_advance_at(rate, now, fps);
    const uint32_t earliest = now + 750U / fps;
    if ((int32_t)(earliest - rate->next) > 0) rate->next = earliest;
}

static inline void tirtc_video_rate_advance(tirtc_video_rate_t *rate, uint32_t now)
{
    tirtc_video_rate_advance_at(rate, now, TIRTC_VIDEO_TARGET_FPS);
}

#endif
