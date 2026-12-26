/* SPDX-License-Identifier: MIT */
#include "vision_alarm.h"

#define SAMPLE_AGE_MS 750u
#define CLAIM_AGE_MS 2000u
#define HANDOFF_AGE_MS 5000u
#define INCIDENT_CLEAR_MS 15000u
#define ALARM_KINDS (VISION_ALARM_FIRE | VISION_ALARM_FALL)

static int within(uint64_t now, uint64_t when, uint64_t max_ms)
{
    return when && now >= when && now - when <= max_ms;
}

void vision_alarm_disarm(VisionAlarm *alarm)
{
    *alarm = (VisionAlarm){.serial = alarm->serial};
}

void vision_alarm_arm(VisionAlarm *alarm, uint64_t now)
{
    vision_alarm_disarm(alarm);
    alarm->armed_at = now;
    alarm->armed = 1;
    alarm->status = VISION_ALARM_ARMED;
}

uint64_t vision_alarm_observe(VisionAlarm *alarm, uint64_t now, uint64_t sample_ms,
                              unsigned candidates, unsigned confirmed)
{
    if (!alarm->armed) return 0;
    if (alarm->status == VISION_ALARM_PENDING && !alarm->claimed &&
        !within(now, alarm->incident_at, CLAIM_AGE_MS))
        vision_alarm_finish(alarm, alarm->serial, VISION_ALARM_EXPIRED);
    if (!within(now, sample_ms, SAMPLE_AGE_MS) || sample_ms <= alarm->armed_at) {
        alarm->clear_since[0] = alarm->clear_since[1] = 0;
        return 0;
    }
    if (sample_ms <= alarm->sampled_at) return 0;
    if (!within(sample_ms, alarm->sampled_at, SAMPLE_AGE_MS))
        alarm->clear_since[0] = alarm->clear_since[1] = 0;
    alarm->sampled_at = sample_ms;
    for (unsigned index = 0; index < 2; ++index) {
        unsigned kind = 1u << index;
        if (!(alarm->latched & kind)) continue;
        if ((candidates | confirmed) & kind) alarm->clear_since[index] = 0;
        else if (!alarm->clear_since[index]) alarm->clear_since[index] = sample_ms;
        else if (sample_ms - alarm->clear_since[index] >= INCIDENT_CLEAR_MS) {
            alarm->latched &= ~kind;
            alarm->clear_since[index] = 0;
        }
    }
    unsigned new_kinds = confirmed & ALARM_KINDS & ~alarm->latched;
    if (!new_kinds || alarm->status == VISION_ALARM_PENDING) return 0;
    if (!++alarm->serial) ++alarm->serial;
    alarm->latched |= new_kinds;
    alarm->kind = new_kinds;
    alarm->incident_at = sample_ms;
    alarm->status = VISION_ALARM_PENDING;
    return alarm->serial;
}

int vision_alarm_can_dispatch(const VisionAlarm *alarm, uint64_t ticket, uint64_t now,
                              uint64_t sample_ms, unsigned confirmed, uint64_t same_source_fire_ms)
{
    /* The detector may publish a quiet frame between observation and claim.
     * Only the same source's recent confirmation can keep that ticket valid. */
    if (same_source_fire_ms >= alarm->incident_at && same_source_fire_ms <= sample_ms &&
        within(now, same_source_fire_ms, SAMPLE_AGE_MS))
        confirmed |= VISION_ALARM_FIRE;
    return alarm->armed && ticket && ticket == alarm->serial &&
        alarm->status == VISION_ALARM_PENDING && !alarm->claimed &&
        sample_ms >= alarm->incident_at && (confirmed & alarm->kind) &&
        within(now, sample_ms, SAMPLE_AGE_MS) &&
        within(now, alarm->incident_at, CLAIM_AGE_MS);
}

void vision_alarm_finish(VisionAlarm *alarm, uint64_t ticket, VisionAlarmStatus result)
{
    if (!ticket || ticket != alarm->serial || alarm->status != VISION_ALARM_PENDING) return;
    alarm->claimed = 0;
    alarm->status = result;
}

int vision_alarm_can_continue(const VisionAlarm *alarm, uint64_t ticket, uint64_t now,
                              const VisionMonitorSnapshot *view)
{
    if (!view || view->sample_ms < alarm->incident_at || !within(now, view->sample_ms, SAMPLE_AGE_MS))
        return 0;
    unsigned events = (view->flame_detected && view->flame_confirmed ? VISION_ALARM_FIRE : 0U) |
                      (view->fall_confirmed ? VISION_ALARM_FALL : 0U);
    return (events & alarm->kind) && alarm->armed && ticket && ticket == alarm->serial && alarm->claimed &&
        alarm->status == VISION_ALARM_PENDING && within(now, alarm->incident_at, HANDOFF_AGE_MS);
}
