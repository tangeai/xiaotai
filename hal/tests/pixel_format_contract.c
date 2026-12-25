// SPDX-License-Identifier: MIT
#include "xiaotai/hal.h"

#ifdef __cplusplus
#define CHECK static_assert
#else
#define CHECK _Static_assert
#endif

CHECK(XIAOTAI_PIXEL_RGB565 == 0 && XIAOTAI_PIXEL_MONO1 == 1 &&
      XIAOTAI_PIXEL_RGB888 == 2 && XIAOTAI_PIXEL_MONO1_VLSB == 3, "existing pixel IDs");
CHECK(XIAOTAI_PIXEL_XRGB8888 == 4, "XRGB8888 is appended");
CHECK(XIAOTAI_CAMERA_H264 == (1u << 4) && XIAOTAI_CAMERA_NV12 == (1u << 5),
      "NV12 must not alias H.264");
CHECK((XIAOTAI_CAMERA_NV12 & (XIAOTAI_CAMERA_YUV422 | XIAOTAI_CAMERA_YUV420_PAIRED |
       XIAOTAI_CAMERA_JPEG | XIAOTAI_CAMERA_RGB565)) == 0, "distinct capture format");
