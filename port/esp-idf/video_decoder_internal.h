// SPDX-License-Identifier: MIT
#pragma once
/* Private backend contract between hal/src/video_decoder.c (L5) and
 * port/esp-idf/video_decoder_jpeg.c (L7) or host test doubles.
 * Uses only port/include/ types so L7 never depends on L5 hal/include/. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/codec.h"
#include "xiaotai/port/err.h"

typedef struct xt_video_decoder xt_video_decoder_t;

enum {
    XT_VIDEO_PIXEL_RGB565 = 0U,
};

typedef struct {
    uint32_t output_pixels;
    uint16_t max_width;
    uint16_t max_height;
    uint32_t max_pixels;
    uint8_t dim_align;
    bool supports_swap_bytes;
    uint8_t max_output_buffers;
} xt_video_decoder_caps_t;

typedef struct {
    xiaotai_codec_t codec;
    uint32_t output_pixel;
    bool swap_bytes;
    uint16_t max_width;
    uint16_t max_height;
    uint32_t timeout_ms;
    uint8_t output_buffers;
} xt_video_decoder_config_t;

typedef struct {
    const uint8_t *data;
    size_t size;
    uint16_t width;
    uint16_t height;
    uint16_t padded_width;
    uint16_t padded_height;
    uint32_t stride_bytes;
    uint32_t pixel;
    bool swap_bytes;
    uint32_t decode_us;
    uint8_t slot_index;
} xt_video_decoder_frame_t;

xiaotai_err_t xt_video_decoder_query(xiaotai_codec_t codec, xt_video_decoder_caps_t *caps);
xiaotai_err_t xt_video_decoder_prewarm(xiaotai_codec_t codec);
xiaotai_err_t xt_video_decoder_open(const xt_video_decoder_config_t *config,
                                    xt_video_decoder_t **out);
xiaotai_err_t xt_video_decoder_decode(xt_video_decoder_t *device,
                                      const uint8_t *bitstream, size_t size,
                                      xt_video_decoder_frame_t *frame);
xiaotai_err_t xt_video_decoder_close(xt_video_decoder_t *device);

/* Shared static internal-RAM priority-inheritance mutex protecting the single
 * on-chip JPEG codec engine across decoder and encoder backends (also guards
 * engine creation/destruction against ESP-IDF's lock-free ISR handler list). */
xiaotai_err_t xt_jpeg_hw_lock(uint32_t timeout_ms);
void xt_jpeg_hw_unlock(void);

/* Prewarm and test-reset hooks implemented by video_encoder_jpeg.c when
 * hardware JPEG encoding is compiled in. Caller MUST hold xt_jpeg_hw_lock(). */
xiaotai_err_t xt_video_encoder_jpeg_prewarm_locked(void);
#ifdef XIAOTAI_VIDEO_DECODER_TEST
void xt_video_encoder_jpeg_test_reset_locked(void);
#endif
