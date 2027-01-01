// SPDX-License-Identifier: MIT
#pragma once
/* Native codec-only consumers compile all media sources directly without
 * linking the board query library. Keep its types but do not require symbols.
 * Component builds explicitly require the full device interface. */
#if defined(XIAOTAI_MEDIA_REQUIRE_HAL) || __has_include("xiaotai/hal.h")
#include "xiaotai/hal.h"
#define MEDIA_HAS_DEVICES 1
#else
#include "../../../hal/include/xiaotai/hal.h"
#define MEDIA_HAS_DEVICES 0
#endif
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"

/* Control opens/closes the codec outside worker lifetime. The camera worker
 * serializes encode and release. One loan per successful
 * encode. Its input remains borrowed until release unless the encoder
 * reports that it has substituted its own scaled input. Failed open/encode leaves
 * no new resource with the caller. */
typedef struct media_encoder media_encoder_t;
typedef struct {
    uint32_t input_format; /* bitmask of accepted raw XIAOTAI_CAMERA_* formats */
    xiaotai_err_t (*query)(const xiaotai_camera_mode_t *, const xiaotai_camera_desc_t *);
    xiaotai_err_t (*open)(const xiaotai_camera_mode_t *, const xiaotai_camera_desc_t *, xiaotai_h264_profile_t,
                          media_encoder_t **);
    xiaotai_err_t (*encode)(media_encoder_t *, const xiaotai_camera_frame_t *, bool, xiaotai_media_frame_t *);
    xiaotai_err_t (*release)(media_encoder_t *, const xiaotai_media_frame_t *);
    xiaotai_err_t (*close)(media_encoder_t *);
} media_encoder_ops_t;
const media_encoder_ops_t *media_encoder_for(xiaotai_video_mode_t mode);

/* Camera worker only. The optional packet staging area is owned by the
 * encoder until close and never aliases the scaled input or HAL packet. */
enum { MEDIA_VIDEO_STAGE_BYTES = 16 * 1024 };
void media_video_scaled(uint32_t us, uint8_t *staging);
