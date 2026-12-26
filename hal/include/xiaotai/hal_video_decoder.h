// SPDX-License-Identifier: MIT
#pragma once
/* ⑤ -> video downlink worker in ④b. Synchronous, one complete compressed
 * picture per decode call. The controller opens a handle before starting its
 * worker and closes it after joining the worker. Serialize calls per handle
 * externally; different callers or sessions contending for a single hardware
 * decode engine are serialized internally using synchronization primitives in
 * internal memory. No reentry and no calls from interrupts or callbacks.
 * Reserve frame-sized decode buffers in bulk/external memory at open so the
 * decode hot path stays allocation-free, bounded and leak-free on every error
 * path. */
#include "xiaotai/hal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xiaotai_hal_video_decoder xiaotai_hal_video_decoder_t;

typedef struct {
    uint32_t output_pixels;       /* bitmask of (1u << XIAOTAI_PIXEL_*) */
    uint16_t max_width;           /* max visible width in pixels */
    uint16_t max_height;          /* max visible height in pixels */
    uint32_t max_pixels;          /* max MCU-padded pixel count supported */
    uint8_t dim_align;            /* worst-case MCU dimension alignment (e.g. 16) */
    bool supports_swap_bytes;     /* hardware can emit byte-swapped RGB565 directly */
    uint8_t max_output_buffers;   /* max concurrent output frame loans (0 or 1: single; 2: ping-pong) */
} xiaotai_hal_video_decoder_caps_t;

typedef struct {
    xiaotai_codec_t codec;        /* XIAOTAI_CODEC_JPEG (extensible to other video codecs) */
    xiaotai_pixel_t output_pixel; /* target pixel format, e.g. XIAOTAI_PIXEL_RGB565 */
    bool swap_bytes;              /* false: native little-endian; true: byte-swapped big-endian */
    uint16_t max_width;           /* max visible width to reserve, 0 selects backend default */
    uint16_t max_height;          /* max visible height to reserve, 0 selects backend default */
    uint32_t timeout_ms;          /* per-frame decode timeout in ms, 0 selects backend default */
    uint8_t output_buffers;       /* concurrent output frame slots (0 or 1: single (default); 2: ping-pong) */
} xiaotai_hal_video_decoder_config_t;

typedef struct {
    const uint8_t *data;          /* read-only decoded pixels until release, size > 0 bytes */
    size_t size;                  /* valid bytes in data (padded_height * stride_bytes) */
    uint16_t width;               /* visible width in pixels */
    uint16_t height;              /* visible height in pixels */
    uint16_t padded_width;        /* MCU-aligned width in pixels, >= width */
    uint16_t padded_height;       /* MCU-aligned height in pixels, >= height */
    uint32_t stride_bytes;        /* row stride in bytes (>= padded_width * bpp) */
    xiaotai_pixel_t pixel;        /* decoded pixel format */
    bool swap_bytes;              /* true when pixels are byte-swapped big-endian */
    uint32_t decode_us;           /* elapsed decode time in microseconds, 0 if unavailable */
    void *release_ctx;            /* opaque loan token, return unchanged to release() */
} xiaotai_hal_video_frame_t;

/* Errors throughout: XIAOTAI_ERR_INVALID_ARG for null required pointers,
 * zero sizes, invalid values or malformed/truncated bitstreams;
 * XIAOTAI_ERR_INVALID_SIZE for frames exceeding configured bounds or buffer
 * capacity; XIAOTAI_ERR_NOT_SUPPORTED for an unavailable codec, pixel format,
 * byte-order option, unsupported subsampling/profile, or effective requested
 * output_buffers exceeding the backend effective max_output_buffers;
 * XIAOTAI_ERR_INVALID_STATE before HAL init or on loan/handle misuse;
 * XIAOTAI_ERR_BUSY for temporary contention, decoding while all configured
 * output slots are on loan or reusing an active loan descriptor address, or
 * close while one or more loan slots remain outstanding;
 * XIAOTAI_ERR_NO_MEM for allocation failure; XIAOTAI_ERR_TIMEOUT when a
 * bounded decode wait expires; XIAOTAI_FAIL for hardware or bitstream faults. */

/* [any] After successful HAL init. Query one video codec identity at a time.
 * Reports supported output pixel formats, dimension/pixel bounds, MCU
 * alignment and byte-swap capability without reserving hardware or buffers. */
xiaotai_err_t xiaotai_hal_video_decoder_query(xiaotai_codec_t codec,
                                              xiaotai_hal_video_decoder_caps_t *caps);

/* [init]/[engine] Optional idempotent, thread-safe boot prewarm. Acquires the
 * persistent hardware decoder engine and its internal DMA descriptors early
 * before network or audio sessions fragment internal memory. Calling again
 * after success is a no-op returning XIAOTAI_OK. Failure leaves no partial
 * resources leaked. Returns XIAOTAI_ERR_NOT_SUPPORTED when no hardware decoder
 * is available for codec. */
xiaotai_err_t xiaotai_hal_video_decoder_prewarm(xiaotai_codec_t codec);

/* [engine] Validate and copy config, reserve aligned session output buffers
 * in bulk/external memory, and ensure the decoder engine is ready. Effective
 * requested slots (slots = config->output_buffers ? config->output_buffers : 1)
 * must not exceed the backend effective limit
 * (effective_max = caps.max_output_buffers ? caps.max_output_buffers : 1);
 * when slots > effective_max, open() must return XIAOTAI_ERR_NOT_SUPPORTED
 * and must not silently clamp or downgrade. Failure leaves *out NULL and
 * releases all session resources with zero leaks. */
xiaotai_err_t xiaotai_hal_video_decoder_open(const xiaotai_hal_video_decoder_config_t *config,
                                             xiaotai_hal_video_decoder_t **out);

/* [engine] Synchronously decode one complete compressed picture (for JPEG:
 * SOI through EOI) into a free decoder-owned output buffer slot (up to the
 * effective output_buffers configured at open, default 1) and lend that frame
 * until release(). Each concurrent loan must use a distinct
 * xiaotai_hal_video_frame_t descriptor address until released. Decoded output
 * may be padded up to MCU boundaries: callers read visible width x height
 * rows with row step stride_bytes (padded_width >= width,
 * padded_height >= height). The caller owns bitstream only for the duration
 * of this call; no pointer to bitstream is retained. Malformed, truncated,
 * oversized or hardware-faulted frames fail safely without leaking memory,
 * clearing *frame, creating no loan and leaving other active loan slots
 * untouched. Decoding into a *frame descriptor address already holding an
 * active loan, or when all configured output buffer slots are on loan,
 * returns XIAOTAI_ERR_BUSY without modifying *frame or active loan slots. */
xiaotai_err_t xiaotai_hal_video_decoder_decode(xiaotai_hal_video_decoder_t *decoder,
                                               const uint8_t *bitstream, size_t size,
                                               xiaotai_hal_video_frame_t *frame);

/* [engine] Return one exact unchanged loan descriptor once. Concurrent loans
 * across multiple slots may be released in any order (FIFO, reverse, or
 * arbitrary). Wrong handle, modified copy, unknown descriptor or duplicate
 * return yields XIAOTAI_ERR_INVALID_STATE without altering active loan slots.
 * A valid return retires only that slot's loan, clears *frame even on device
 * failure, and leaves all other active loan slots unaffected. */
xiaotai_err_t xiaotai_hal_video_decoder_release(xiaotai_hal_video_decoder_t *decoder,
                                                xiaotai_hal_video_frame_t *frame);

/* [engine] Stop admitting work, release all outstanding loan slots and join
 * the worker before close. If one or more loan slots remain unreturned,
 * close() must return XIAOTAI_ERR_BUSY immediately, leaving the handle live
 * and active loan slots intact. Otherwise consumes the live handle and frees
 * all session buffers with zero leaks even if hardware teardown reports an
 * error. */
xiaotai_err_t xiaotai_hal_video_decoder_close(xiaotai_hal_video_decoder_t *decoder);

/* Optional decoded-frame acceleration, independent of the decoder backend.
 * One worker owns each handle. Do not call from interrupts or frame callbacks.
 * Open reserves a fixed output viewport. No allocation in the frame path.
 * Unsupported viewport or unavailable hardware: NOT_SUPPORTED, *out = NULL.
 * Width and height are nonzero pixels. No device is selected by the caller. */
typedef struct xiaotai_hal_video_cover xiaotai_hal_video_cover_t;
xiaotai_err_t xiaotai_hal_video_cover_open(uint16_t width, uint16_t height,
                                            xiaotai_hal_video_cover_t **out);

/* Rotate the visible source 90 degrees clockwise, center crop to the target
 * aspect and scale to fill. Only native XRGB8888 is accepted. The destination
 * is tightly packed (width * height * 4 bytes) and must not overlap the source.
 * Borrow both ranges only until return, even on failure. A decoder loan and
 * its release token stay with the caller. Ignore output on failure and use
 * software fitting if desired. No implicit fallback or device-side retry. */
xiaotai_err_t xiaotai_hal_video_cover_rotate90(xiaotai_hal_video_cover_t *cover,
                                              const xiaotai_hal_video_frame_t *source,
                                              uint8_t *output, size_t capacity);

/* Consume the handle after the last call returns. NULL is a no-op. */
void xiaotai_hal_video_cover_close(xiaotai_hal_video_cover_t *cover);

#ifdef __cplusplus
}
#endif
