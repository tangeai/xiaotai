#ifndef VISION_RULES_H
#define VISION_RULES_H

#include <stddef.h>
#include <stdint.h>

#define VISION_RULES_MAX_BOXES 16u
#define VISION_RULES_MAX_TRACKS 4u

/* Coordinates refer to the same uncropped scene on every frame. */
typedef struct {
    float x0, y0, x1, y1, score;
} VisionBox;

typedef struct {
    VisionBox last_box, upright_box;
    uint64_t seen_ms, upright_since_ms, upright_ms, descent_ms, low_since_ms, strong_low_since_ms;
    unsigned upright_frames, low_frames, strong_low_frames;
    float fall_score;
    int active, descending, descent_observed, missed;
    int fall_suspected, fall_confirmed;
} VisionTrack;

/* Single worker owns this state. Reset when capture stops or changes scene. */
typedef struct {
    VisionTrack tracks[VISION_RULES_MAX_TRACKS];
    uint64_t last_ms, flame_since_ms, flame_seen_ms;
    unsigned flame_frames;
    int has_time;
    float flame_score; /* Latest local visual evidence, 0 when unavailable. */
    float fall_score;  /* Normalized motion/pose evidence, not probability. */
    int flame_detected, fall_suspected;
    int fall_confirmed; /* Sustained, directly observed low pose after a tracked drop. */
} VisionRules;

void vision_rules_reset(VisionRules *rules);
/* people supplies up to VISION_RULES_MAX_BOXES candidates in detector order.
 * A zero count is a processed frame without a visible person. A missing or
 * invalid flame score is interpreted as zero. */
void vision_rules_update(VisionRules *rules, uint64_t now_ms,
                         const VisionBox *people, size_t count,
                         float flame_confidence);

#endif
