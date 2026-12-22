// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/hal.h"
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"

/* Control opens/closes the codec outside worker lifetime. The camera worker
 * serializes encode and release. One loan per successful
 * encode. Its input remains borrowed until release. Failed open/encode leaves
 * no new resource with the caller. */
typedef struct media_encoder media_encoder_t;
typedef struct {
    uint32_t input_format;
    xiaotai_err_t (*open)(const xiaotai_camera_mode_t *, media_encoder_t **);
    xiaotai_err_t (*encode)(media_encoder_t *, const xiaotai_camera_frame_t *, bool, xiaotai_media_frame_t *);
    xiaotai_err_t (*release)(media_encoder_t *, const xiaotai_media_frame_t *);
    void (*close)(media_encoder_t *);
} media_encoder_ops_t;
const media_encoder_ops_t *media_encoder_for(xiaotai_video_mode_t mode);
