// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CAMERA_API_VERSION_MAJOR 1U
#define XIAOTAI_CAMERA_API_VERSION_MINOR 1U
#define XIAOTAI_CAMERA_API_VERSION_PATCH 0U

/* Select one advertised mode bit per stream. From 1.1, a capture endpoint
 * may accept XIAOTAI_FORMAT_NV12. Unsupported formats fail at open. */
#define XIAOTAI_CAMERA_CAPTURE 1U

typedef xiaotai_stream_ops_t xiaotai_camera_ops_t;

#ifdef __cplusplus
}
#endif
