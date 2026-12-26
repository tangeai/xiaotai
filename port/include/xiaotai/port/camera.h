// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CAMERA_API_VERSION_MAJOR 1U
#define XIAOTAI_CAMERA_API_VERSION_MINOR 3U
#define XIAOTAI_CAMERA_API_VERSION_PATCH 0U

/* Select one advertised mode bit per stream. From 1.1, a capture endpoint
 * may accept XIAOTAI_FORMAT_NV12. Unsupported formats fail at open. */
#define XIAOTAI_CAMERA_CAPTURE 1U

typedef xiaotai_stream_ops_t xiaotai_camera_ops_t;

/* Optional 1.2 feature, never an open mode. Check minor, feature,
 * full ops_size and both callbacks first. Request the next independent
 * access unit on an open H.264 stream. A successful request is not a
 * promise about a particular frame. Query the actual live loan (0 or 1).
 * Non-H.264 streams return NOT_SUPPORTED. Errors leave output unchanged. */
#define XIAOTAI_CAMERA_KEYFRAME 2U

/* Optional 1.3 capture features, never modes. Each bit guarantees that
 * endpoint zero can encode H.264 at that visible width and height after
 * rotation. Config, loan metadata and encoded picture must agree. Report
 * only sizes known before open, with CAPTURE and KEYFRAME. A provider may
 * support several. Zero bits or minor < 3: no exact size guarantee. These
 * bits neither extend the operations table nor change raw capture. */
#define XIAOTAI_CAMERA_ENC_1280X720 4U
#define XIAOTAI_CAMERA_ENC_960X720  8U
#define XIAOTAI_CAMERA_ENC_720X960 16U

typedef struct {
    xiaotai_camera_ops_t stream;
    xiaotai_err_t (*request_keyframe)(xiaotai_stream_t *);
    xiaotai_err_t (*is_keyframe)(xiaotai_loan_t *, uint32_t *out);
} xiaotai_camera_control_ops_t;

#ifdef __cplusplus
}
#endif
