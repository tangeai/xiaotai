// SPDX-License-Identifier: MIT
#pragma once
#include "vision_rules.h"
#include <stdbool.h>
#include "vision_state.h"

enum { VISION_PEOPLE_MAX = 12 };
typedef struct {
    uint64_t generation, sequence, sampled_ms;
    unsigned count;
    bool continuous, changed, flicker, detector_ready;
    float spatial, temporal;
    VisionBox regions[VISION_PEOPLE_MAX];
} VisionSample;

/* Owner-only history. A repeated UI poll cannot count as another sample. */
typedef struct {
    VisionRules rules;
    uint64_t generation, sequence;
    uint64_t alarm_hits[16];
    unsigned alarm_frames, alarm_flicker_mask;
    VisionMonitorSnapshot view;
} VisionEvidence;

bool vision_evidence_record(VisionEvidence *state, uint64_t generation, const VisionSample *scene);
bool vision_evidence_event(VisionEvidence *state, uint64_t generation, const void *data, size_t bytes);
