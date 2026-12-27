// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/codec.h"

/* Encoding identity only. Rate, channels and framing remain separate.
 * Preserve the shared codec IDs, including gaps between values. */
typedef enum {
    XIAOTAI_FORMAT_AUDIO_NONE = XIAOTAI_CODEC_NONE,
    XIAOTAI_FORMAT_AUDIO_G711A = XIAOTAI_CODEC_G711A,
    XIAOTAI_FORMAT_AUDIO_OPUS = XIAOTAI_CODEC_OPUS,
    XIAOTAI_FORMAT_AUDIO_PCM16 = XIAOTAI_CODEC_PCM16,
    XIAOTAI_FORMAT_AUDIO_G711U = XIAOTAI_CODEC_G711U,
} xiaotai_audio_format_t;

typedef enum {
    XIAOTAI_FORMAT_VIDEO_NONE = XIAOTAI_CODEC_NONE,
    XIAOTAI_FORMAT_VIDEO_JPEG = XIAOTAI_CODEC_JPEG,
    XIAOTAI_FORMAT_VIDEO_H264 = XIAOTAI_CODEC_H264,
} xiaotai_video_format_t;

/* Append only. The first five IDs preserve display pixel layouts. */
typedef enum {
    XIAOTAI_FORMAT_PIXEL_RGB565 = 0,
    XIAOTAI_FORMAT_PIXEL_MONO1 = 1,       /* row-major, MSB first */
    XIAOTAI_FORMAT_PIXEL_RGB888 = 2,      /* B, G, R in memory */
    XIAOTAI_FORMAT_PIXEL_MONO1_VLSB = 3,  /* vertical bytes, LSB at top */
    XIAOTAI_FORMAT_PIXEL_XRGB8888 = 4,    /* B, G, R, unused */
    XIAOTAI_FORMAT_PIXEL_YUYV = 5,
    XIAOTAI_FORMAT_PIXEL_NV12 = 6,
    XIAOTAI_FORMAT_PIXEL_YUV420_PAIRED = 7, /* alternating UYY and VYY rows */
} xiaotai_pixel_format_t;

/* Constant frame profile tags only. Zero is PCMA here, never video NONE.
 * Both A-law profiles reduce to one encoding, so this mapping loses rate. */
#define XIAOTAI_FORMAT_PROFILE_CODEC(tag) \
    ((tag) == 0 || (tag) == 3 ? XIAOTAI_CODEC_G711A : \
     (tag) == 1 ? XIAOTAI_CODEC_H264 : \
     (tag) == 2 ? XIAOTAI_CODEC_JPEG : \
     (tag) == 4 ? XIAOTAI_CODEC_OPUS : XIAOTAI_CODEC_NONE)
