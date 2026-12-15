/* SPDX-License-Identifier: MIT */
#ifndef VISION_ALARM_H
#define VISION_ALARM_H

#include <stdint.h>

enum { VISION_ALARM_FIRE = 1u, VISION_ALARM_FALL = 2u };
typedef enum {
    VISION_ALARM_OFF, VISION_ALARM_ARMED, VISION_ALARM_PENDING,
    VISION_ALARM_REQUESTED, VISION_ALARM_BUSY, VISION_ALARM_UNAVAILABLE,
    VISION_ALARM_FAILED, VISION_ALARM_EXPIRED, VISION_ALARM_AUTH_LOST
} VisionAlarmStatus;

/* The owner serializes access. Times are local monotonic milliseconds.
 * sample_ms == 0 denotes a stopped, paused or otherwise unavailable camera. */
typedef struct {
    uint64_t serial, armed_at, sampled_at, incident_at;
    uint64_t clear_since[2];
    VisionAlarmStatus status;
    unsigned kind, latched;
    int armed, claimed;
} VisionAlarm;

void vision_alarm_arm(VisionAlarm *alarm, uint64_t now);
void vision_alarm_disarm(VisionAlarm *alarm);
uint64_t vision_alarm_observe(VisionAlarm *alarm, uint64_t now, uint64_t sample_ms,
                              unsigned candidates, unsigned confirmed);
/* same_source_fire_ms is zero after a camera gap or source change. */
int vision_alarm_can_dispatch(const VisionAlarm *alarm, uint64_t ticket, uint64_t now,
                              uint64_t sample_ms, unsigned confirmed, uint64_t same_source_fire_ms);
int vision_alarm_can_continue(const VisionAlarm *alarm, uint64_t ticket, uint64_t now);
void vision_alarm_finish(VisionAlarm *alarm, uint64_t ticket, VisionAlarmStatus result);

#endif
