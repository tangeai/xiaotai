#ifndef VISION_MONITOR_H
#define VISION_MONITOR_H

typedef enum {
    VISION_OFF, VISION_STARTING, VISION_ACTIVE, VISION_PAUSED, VISION_ERROR
} VisionMonitorState;
typedef struct {
    VisionMonitorState state;
    int enabled, flame_available, fall_available, flame_detected, fall_suspected;
    unsigned flame_candidate_percent, fall_percent;
    int error;
} VisionMonitorSnapshot;

void vision_monitor_set_enabled(int enabled);
void vision_monitor_snapshot(VisionMonitorSnapshot *out);
void vision_monitor_shutdown(void);
#endif
