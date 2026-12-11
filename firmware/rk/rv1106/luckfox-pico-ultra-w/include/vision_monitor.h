#ifndef VISION_MONITOR_H
#define VISION_MONITOR_H

#include <stdint.h>

typedef enum {
    VISION_OFF, VISION_STARTING, VISION_ACTIVE, VISION_PAUSED, VISION_ERROR
} VisionMonitorState;
typedef struct {
    VisionMonitorState state;
    int enabled, flame_available, fall_available, flame_detected, fall_suspected;
    int flame_confirmed, fall_confirmed;
    uint64_t sample_ms, same_source_fire_ms;
    unsigned flame_candidate_percent, flame_evidence_percent, flame_alarm_frames, fall_percent;
    uint64_t frames, flame_motion_frames, flame_evidence_frames, flame_confirmed_frames;
    int error;
} VisionMonitorSnapshot;

void vision_monitor_set_enabled(int enabled);
void vision_monitor_snapshot(VisionMonitorSnapshot *out);
void vision_monitor_shutdown(void);
#endif
