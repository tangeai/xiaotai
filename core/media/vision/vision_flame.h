// SPDX-License-Identifier: MIT
#ifndef VISION_FLAME_H
#define VISION_FLAME_H

#include <stdint.h>

#define VISION_FLAME_COLUMNS 64u
#define VISION_FLAME_ROWS 48u
#define VISION_FLAME_CELLS (VISION_FLAME_COLUMNS * VISION_FLAME_ROWS)

/* Single-worker state. Stores downsampled color and intensity, never full images. */
typedef struct {
    uint8_t intensity[VISION_FLAME_CELLS], warm[VISION_FLAME_CELLS];
    unsigned width, height, area, left, right, top, bottom, activity;
    unsigned broad;
    float candidate_score;
    uint64_t alarm_hits[16];
    unsigned alarm_frames, alarm_flicker_mask;
    int alarm_same_source, alarm_flicker;
} VisionFlame;

void vision_flame_reset(VisionFlame *flame);
/* Tightly packed RGB888 in a fixed view. Updates candidate_score with the
 * current spatial evidence and returns separate temporal alarm evidence.
 * Scores are heuristic. Small, distant or nearly static flames may be missed.
 * Reset between camera sessions. */
float vision_flame_update(VisionFlame *flame, const uint8_t *rgb,
                          unsigned width, unsigned height);
/* Call once after vision_flame_update for each processed frame. The independent
 * alarm requires repeated changes in a continuous source. */
int vision_flame_confirm_alarm(VisionFlame *flame, uint64_t now_ms);

#endif
