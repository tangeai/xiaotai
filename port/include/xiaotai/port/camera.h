// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CAMERA_API_VERSION_MAJOR 1U
#define XIAOTAI_CAMERA_API_VERSION_MINOR 0U
#define XIAOTAI_CAMERA_API_VERSION_PATCH 0U

/* Select one advertised mode bit per stream. */
#define XIAOTAI_CAMERA_CAPTURE 1U

typedef xiaotai_stream_ops_t xiaotai_camera_ops_t;

#ifdef __cplusplus
}
#endif
