// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/board_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/* These controls extend the normal audio and camera part descriptors. Only the
 * owning worker may change a mode or access metadata of its last read. */
typedef struct {
    uint64_t pts_us;
    int event, loud, event_error;
    float level_db;
} xt_capture_info_t;

int xt_hal_av_recover(void);
int xt_hal_av_volume(void);
void xt_hal_av_output_mode(bool limited_gain, unsigned timeout_ms);
void xt_hal_av_detect(bool enabled);
void xt_hal_av_capture_info(xt_capture_info_t *out);
void xt_hal_av_flush(void);
bool xt_hal_camera_portrait(void);
void xt_hal_camera_key(void);
bool xt_hal_camera_is_key(void);

#ifdef __cplusplus
}
#endif
