// SPDX-License-Identifier: MIT
#include "scene_evidence.h"
#include "vision_alarm.h"
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include <string.h>
#include "xiaotai/media_control.h"

static void copied_observation(void)
{
    VisionEvidence evidence = {0};
    xiaotai_media_observation_t row = {
        .generation = 10, .sequence = 1, .sampled_ms = 2000,
        .version = XIAOTAI_MEDIA_OBSERVATION_VERSION, .bytes = sizeof(row),
        .flags = XIAOTAI_MEDIA_OBSERVATION_CONTINUOUS | XIAOTAI_MEDIA_OBSERVATION_CHANGED |
                 XIAOTAI_MEDIA_OBSERVATION_PERIODIC | XIAOTAI_MEDIA_OBSERVATION_REGIONS_READY,
        .spatial = .8f, .temporal = .9f, .count = 1, .regions = {{0, .2f, 1, .9f, .8f}}
    };
    uint8_t copy[sizeof(row) + 1];
    memcpy(copy + 1, &row, sizeof(row));
    assert(!vision_evidence_event(&evidence, 9, copy + 1, sizeof(row)));
    assert(!vision_evidence_event(&evidence, 10, copy + 1, sizeof(row) - 1));
    assert(vision_evidence_event(&evidence, 10, copy + 1, sizeof(row)));
    assert(!vision_evidence_event(&evidence, 10, &row, sizeof(row)));
    row.sequence = 2;
    row.sampled_ms += 250;
#define REJECT(change) do { \
    xiaotai_media_observation_t bad = row; \
    bad.change; \
    assert(!vision_evidence_event(&evidence, 10, &bad, sizeof(bad))); \
    assert(evidence.sequence == 1 && evidence.view.frames == 1); \
} while (0)
    REJECT(version++);
    REJECT(bytes--);
    REJECT(count = 13);
    REJECT(flags |= 128u);
    REJECT(reserved = 1);
    REJECT(regions[1].score = 1);
    REJECT(flags &= ~XIAOTAI_MEDIA_OBSERVATION_REGIONS_READY);
    REJECT(regions[0].score = NAN);
    REJECT(regions[0].y1 = .1f);
    REJECT(temporal = INFINITY);
    REJECT(spatial = -.1f);
#undef REJECT
    assert(vision_evidence_event(&evidence, 10, &row, sizeof(row)));
    assert(evidence.view.flame_alarm_frames == 2);
    row.sequence += 2;
    row.sampled_ms += 250;
    assert(vision_evidence_event(&evidence, 10, &row, sizeof(row)));
    assert(evidence.view.flame_alarm_frames == 1);
    ++row.sequence;
    row.sampled_ms = 1;
    assert(vision_evidence_event(&evidence, 10, &row, sizeof(row)));
    assert(evidence.view.flame_alarm_frames == 1);
}
static void no_false_alarm(void)
{
    for (int scenario = 0; scenario < 5; ++scenario) {
        VisionEvidence e = {0};
        VisionAlarm a = {0};
        vision_alarm_arm(&a, 1);
        VisionSample s = {.generation = 8, .continuous = 1, .changed = 1, .flicker = 1};
        for (unsigned i = 1; i <= 9; ++i) {
            s.sequence = i;
            s.sampled_ms = 100 + (i - 1) * 250;
            s.spatial = scenario == 0 ? 0 : scenario == 1 ? .54f : .8f;
            s.temporal = scenario == 0 ? 0 : scenario == 2 ? .54f : .9f;
            if (scenario == 3 && i == 5) s.spatial = 0;
            if (scenario == 4 && i == 5) s.temporal = 0;
            assert(vision_evidence_record(&e, 8, &s));
            assert(!e.view.flame_confirmed && !e.view.same_source_fire_ms);
            assert(!vision_alarm_observe(&a, s.sampled_ms, s.sampled_ms,
                                         e.view.flame_detected, e.view.flame_confirmed));
        }
    }
}

int main(void)
{
    no_false_alarm();
    copied_observation();
    VisionEvidence e = {0};
    VisionSample row = {.generation = 9,
                                 .continuous = 1,
                                 .changed = 1,
                                 .flicker = 1,
                                 .spatial = .7f,
                                 .temporal = .9f};
    assert(!vision_evidence_record(&e, 9, &row));
    for (unsigned i = 0; i < 5; i++) {
        row.sequence = i + 1;
        row.sampled_ms = 100 + i * 250;
        assert(!vision_evidence_record(&e, 8, &row));
        assert(vision_evidence_record(&e, 9, &row));
        assert(!vision_evidence_record(&e, 9, &row));
        assert(e.view.flame_confirmed == (i == 4) && e.view.frames == i + 1);
    }
    assert(e.view.same_source_fire_ms == 1100 && !e.view.fall_confirmed);
    ++row.sequence;
    row.sampled_ms += 100;
    row.spatial = 0;
    assert(vision_evidence_record(&e, 9, &row));
    assert(!e.view.flame_confirmed && !e.view.same_source_fire_ms && !e.view.flame_alarm_frames);
    row.spatial = .7f;
    row.sequence += 2;
    row.sampled_ms += 300;
    assert(vision_evidence_record(&e, 9, &row));
    assert(e.view.flame_alarm_frames == 1 && !e.view.flame_confirmed && !e.view.same_source_fire_ms);
    row.generation++;
    row.sequence = 1;
    assert(vision_evidence_record(&e, 10, &row) && e.view.frames == 1);
    row.sequence++;
    row.continuous = 0;
    assert(vision_evidence_record(&e, 10, &row) && !e.view.flame_alarm_frames);
    VisionAlarm a = {0};
    unsigned fire = VISION_ALARM_FIRE;
    assert(!vision_alarm_observe(&a, 500, 500, fire, fire));
    vision_alarm_arm(&a, 1000);
    assert(!vision_alarm_observe(&a, 1800, 1000, fire, fire));
    uint64_t ticket = vision_alarm_observe(&a, 2100, 1990, fire, fire);
    assert(ticket && vision_alarm_can_dispatch(&a, ticket, 2110, 1990, fire, 1990));
    assert(!vision_alarm_can_dispatch(&a, ticket, 3110, 1990, fire, 1990));
    a.claimed = 1;
    VisionMonitorSnapshot view = {.sample_ms = 1990, .flame_detected = 1, .flame_confirmed = 1};
    assert(vision_alarm_can_continue(&a, ticket, 2110, &view));
    assert(!vision_alarm_can_continue(&a, ticket, 2741, &view));
    view.flame_detected = 0;
    assert(!vision_alarm_can_continue(&a, ticket, 2110, &view));
    vision_alarm_finish(&a, ticket, VISION_ALARM_REQUESTED);
    assert(!vision_alarm_observe(&a, 2400, 2300, fire, fire));
    vision_alarm_disarm(&a);
    assert(!vision_alarm_can_continue(&a, ticket, 2450, &view));
    puts("vision: alarm authorization and stale claims passed");
}
