// SPDX-License-Identifier: MIT
#pragma once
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
enum { VISION_ALARM_FIRE = 1u, VISION_ALARM_FALL = 2u };
typedef enum {
    VISION_ALARM_OFF, VISION_ALARM_ARMED, VISION_ALARM_PENDING,
    VISION_ALARM_REQUESTED, VISION_ALARM_BUSY, VISION_ALARM_UNAVAILABLE,
    VISION_ALARM_FAILED, VISION_ALARM_EXPIRED, VISION_ALARM_AUTH_LOST
} VisionAlarmStatus;
