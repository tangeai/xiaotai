// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XT_DETECTIONS_MAX 12
/* Coordinates refer to the same uncropped scene on every frame. One task
 * owns each detector. run borrows RGB888 pixels and the output array only
 * for the call and returns a detection count or a negative errno. */
typedef struct { float x0, y0, x1, y1, score; } xt_detection_t;
typedef struct xt_detector xt_detector_t;
int xt_detector_open(xt_detector_t **detector);
int xt_detector_run(xt_detector_t *detector,const uint8_t *rgb,unsigned width,unsigned height,
                    xt_detection_t out[XT_DETECTIONS_MAX]);
/* A failed open can leave a closing handle. Keep it on this worker
 * and retry close only, until the handle is cleared. */
int xt_detector_close(xt_detector_t **detector);

#ifdef __cplusplus
}
#endif
