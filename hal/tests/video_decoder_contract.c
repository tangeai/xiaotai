// SPDX-License-Identifier: MIT
#include "xiaotai/hal_video_decoder.h"

/* Compile the same consumer as C11 and C++17 without linking a backend. */
#ifdef __cplusplus
#include <type_traits>
#define CHECK_TYPE(expr, type) static_assert(std::is_same<decltype(expr), type>::value, #expr)
#define CHECK static_assert
#else
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#define CHECK _Static_assert
#endif

typedef xiaotai_hal_video_decoder_t decoder_t;
typedef xiaotai_hal_video_decoder_caps_t caps_t;
typedef xiaotai_hal_video_decoder_config_t config_t;
typedef xiaotai_hal_video_frame_t frame_t;
typedef xiaotai_hal_video_cover_t cover_t;

CHECK_TYPE(&xiaotai_hal_video_cover_open, xiaotai_err_t (*)(uint16_t, uint16_t, cover_t **));
CHECK_TYPE(&xiaotai_hal_video_cover_rotate90,
           xiaotai_err_t (*)(cover_t *, const frame_t *, uint8_t *, size_t));
CHECK_TYPE(&xiaotai_hal_video_cover_close, void (*)(cover_t *));

CHECK_TYPE(&xiaotai_hal_video_decoder_query, xiaotai_err_t (*)(xiaotai_codec_t, caps_t *));
CHECK_TYPE(&xiaotai_hal_video_decoder_prewarm, xiaotai_err_t (*)(xiaotai_codec_t));
CHECK_TYPE(&xiaotai_hal_video_decoder_open, xiaotai_err_t (*)(const config_t *, decoder_t **));
CHECK_TYPE(&xiaotai_hal_video_decoder_decode,
           xiaotai_err_t (*)(decoder_t *, const uint8_t *, size_t, frame_t *));
CHECK_TYPE(&xiaotai_hal_video_decoder_release, xiaotai_err_t (*)(decoder_t *, frame_t *));
CHECK_TYPE(&xiaotai_hal_video_decoder_close, xiaotai_err_t (*)(decoder_t *));

CHECK(XIAOTAI_CODEC_H265 == 7 && XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_H265), "H265");
CHECK(!XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_NONE) && !XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_PCM16) &&
      !XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_G711A) && !XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_G711U) &&
      !XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_OPUS), "absent and audio codecs");
CHECK(XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_JPEG), "JPEG");
CHECK(XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_H264), "H264");
CHECK(XIAOTAI_PIXEL_RGB565 == 0, "RGB565");

#define FIELD(record, member, type) CHECK_TYPE(((record *)0)->member, type)
FIELD(caps_t, output_pixels, uint32_t);
FIELD(caps_t, max_width, uint16_t);
FIELD(caps_t, max_height, uint16_t);
FIELD(caps_t, max_pixels, uint32_t);
FIELD(caps_t, dim_align, uint8_t);
FIELD(caps_t, supports_swap_bytes, bool);
FIELD(caps_t, max_output_buffers, uint8_t);

FIELD(config_t, codec, xiaotai_codec_t);
FIELD(config_t, output_pixel, xiaotai_pixel_t);
FIELD(config_t, swap_bytes, bool);
FIELD(config_t, max_width, uint16_t);
FIELD(config_t, max_height, uint16_t);
FIELD(config_t, timeout_ms, uint32_t);
FIELD(config_t, output_buffers, uint8_t);

FIELD(frame_t, data, const uint8_t *);
FIELD(frame_t, size, size_t);
FIELD(frame_t, width, uint16_t);
FIELD(frame_t, height, uint16_t);
FIELD(frame_t, padded_width, uint16_t);
FIELD(frame_t, padded_height, uint16_t);
FIELD(frame_t, stride_bytes, uint32_t);
FIELD(frame_t, pixel, xiaotai_pixel_t);
FIELD(frame_t, swap_bytes, bool);
FIELD(frame_t, decode_us, uint32_t);
FIELD(frame_t, release_ctx, void *);
