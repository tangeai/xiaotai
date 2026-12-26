// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/media_control.h"

/* Private assembly hook. RGB888 is tightly packed, read-only and borrowed
 * only for this synchronous call. No camera loan is held. The consumer
 * may allocate worker state and fill only flags, scores and regions.
 * A failed close keeps state for retry on that same camera worker. */
typedef struct {
    int (*sample)(void **state, const uint8_t *rgb, unsigned width, unsigned height,
                  xiaotai_media_observation_t *result);
    int (*close)(void **state);
} xt_image_consumer_t;

#ifdef XT_SCENE_CONSUMER
extern const xt_image_consumer_t XT_SCENE_CONSUMER;
#endif
