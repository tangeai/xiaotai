// SPDX-License-Identifier: MIT
#pragma once
#include "capture.h"
typedef struct {
    uint64_t valid_samples, inferences, gaps, total_us, max_us, triggered;
    unsigned threshold_ppm;
    int error, peak, input_min, input_max;
    float score, max_score, rms, threshold;
    bool ready, warmed, cooldown;
    size_t used, capacity;
} xiaotai_media_wake_status_t;
void xt_wake_configure(unsigned threshold_ppm,xiaotai_media_wake_status_t *view);
void xt_wake_feed(const SensePcmFrame *frame,xiaotai_media_wake_status_t *view);
void xt_wake_suspend(void);
