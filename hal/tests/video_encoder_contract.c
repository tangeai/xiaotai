// SPDX-License-Identifier: MIT
/* An encoder can declare its frame pointer before the HAL defines the layout. */
struct xiaotai_camera_frame;
#include "xiaotai/hal_video_encoder.h"

/* Compile the same consumer as C11 and C++17 without linking a backend. */
#ifdef __cplusplus
#include <type_traits>
#define CHECK_TYPE(expr, type) static_assert(std::is_same<decltype(expr), type>::value, #expr)
#define CHECK static_assert
#else
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#define CHECK _Static_assert
#endif

typedef xiaotai_hal_video_encoder_t encoder_t;
typedef xiaotai_hal_video_encoder_caps_t caps_t;
typedef xiaotai_hal_video_encoder_config_t config_t;
typedef xiaotai_hal_video_packet_t packet_t;

CHECK_TYPE((const struct xiaotai_camera_frame *)0, const xiaotai_camera_frame_t *);
CHECK_TYPE(&xiaotai_hal_video_encoder_query, xiaotai_err_t (*)(xiaotai_codec_t, caps_t *));
CHECK_TYPE(&xiaotai_hal_video_encoder_open, xiaotai_err_t (*)(const config_t *, encoder_t **));
CHECK_TYPE(&xiaotai_hal_video_encoder_encode,
           xiaotai_err_t (*)(encoder_t *, const xiaotai_camera_frame_t *, bool, packet_t *));
CHECK_TYPE(&xiaotai_hal_video_encoder_release, xiaotai_err_t (*)(encoder_t *, packet_t *));
CHECK_TYPE(&xiaotai_hal_video_encoder_close, xiaotai_err_t (*)(encoder_t *));

CHECK(XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_H264), "Annex B");
CHECK(XIAOTAI_CODEC_H265 == 7 && XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_H265), "H265");
CHECK(!XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_NONE) && !XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_PCM16) &&
      !XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_G711A) && !XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_G711U) &&
      !XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_OPUS), "absent and audio codecs");
CHECK(XIAOTAI_CODEC_IS_VIDEO(XIAOTAI_CODEC_JPEG), "JPEG");
CHECK(XIAOTAI_HAL_VIDEO_QP_MAX == 51, "H.264 QP");
CHECK(XIAOTAI_HAL_VIDEO_QUALITY_MAX == 100, "JPEG quality");

#define FIELD(record, member, type) CHECK_TYPE(((record *)0)->member, type)
FIELD(caps_t, input_formats, uint32_t);
FIELD(caps_t, max_width, uint16_t);
FIELD(caps_t, max_height, uint16_t);
FIELD(caps_t, max_fps, uint8_t);
FIELD(config_t, codec, xiaotai_codec_t);
FIELD(config_t, input, xiaotai_camera_mode_t);
FIELD(config_t, rows, uint16_t);
FIELD(config_t, full_range, bool);
FIELD(config_t, bitrate_bps, uint32_t);
FIELD(config_t, key_interval, uint8_t);
FIELD(config_t, min_qp, uint8_t);
FIELD(config_t, max_qp, uint8_t);
FIELD(config_t, quality, uint8_t);
FIELD(config_t, output_capacity, size_t);
FIELD(packet_t, data, const uint8_t *);
FIELD(packet_t, size, size_t);
FIELD(packet_t, timestamp_ms, uint32_t);
FIELD(packet_t, encode_us, uint32_t);
FIELD(packet_t, key, bool);
FIELD(packet_t, sps, bool);
FIELD(packet_t, pps, bool);
FIELD(packet_t, idr, bool);
FIELD(packet_t, release_ctx, void *);
