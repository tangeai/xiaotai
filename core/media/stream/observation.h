// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Private handoff within the pipeline. Consume or copy a 20 ms block during
 * the call. No device objects or callbacks cross the public control API. */
typedef struct {
    const int16_t *pcm;
    uint64_t pts_us;
    uint64_t sequence, generation;
    float db;
    int event, loud, event_error;
    bool playing;
} xt_pcm_observation_t;

void xt_listener_observe(const xt_pcm_observation_t *observation);
