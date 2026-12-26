// SPDX-License-Identifier: MIT
#include "scene_evidence.h"
#include "xiaotai/media_control.h"
#include <math.h>
#include <string.h>

/* Motion alone, even if periodic, is never evidence of a fire.
 * Require a current spatial candidate and the detector's entry threshold
 * on every hit. Hysteresis is for the display only. */
static bool candidate(const VisionSample *s)
{
    return s->continuous && s->spatial >= 0.55f && s->spatial <= 1.0f &&
           s->temporal >= 0.55f && s->temporal <= 1.0f;
}

static bool confirm(VisionEvidence *flame, const VisionSample *scene)
{
    uint64_t now_ms = scene->sampled_ms;
    enum { ALARM_FRAMES = 5, ALARM_DURATION_MS = 1000, ALARM_GAP_MS = 750, ALARM_WINDOW_MS = 2000 };
    uint64_t *hits = flame->alarm_hits;
    unsigned count = flame->alarm_frames;
    unsigned flicker = flame->alarm_flicker_mask;
    if (!scene->continuous || (count && (now_ms < hits[count - 1] || now_ms - hits[count - 1] > ALARM_GAP_MS)))
        count = flicker = 0;

    /* Quiet samples can separate changes in the same region. They can keep
     * their recent history but can never supply a new hit or trigger a call. */
    int fresh = scene->continuous && scene->changed;
    int append = fresh && (!count || now_ms > hits[count - 1]);
    unsigned expired = 0;
    while (expired < count && now_ms - hits[expired] > ALARM_WINDOW_MS) ++expired;
    if (!expired && append && count == sizeof(flame->alarm_hits) / sizeof(*hits)) ++expired;
    if (expired) {
        count -= expired;
        flicker >>= expired;
        memmove(hits, hits + expired, count * sizeof(*hits));
    }
    if (append) {
        /* Keep one bit per hit, in the same order as the timestamps. */
        if (scene->flicker) flicker |= 1u << count;
        hits[count++] = now_ms;
    }
    flame->alarm_flicker_mask = flicker;
    flame->alarm_frames = count;
    return append && count >= ALARM_FRAMES && now_ms - hits[0] >= ALARM_DURATION_MS &&
           (flicker & (flicker - 1u)); /* At least two hits show opposing changes. */
}

static unsigned percent(float n)
{
    return (unsigned)(n * 100.0f + 0.5f);
}

bool vision_evidence_record(VisionEvidence *state, uint64_t generation, const VisionSample *scene)
{
    if (!state || !scene || !generation || scene->generation != generation || !scene->sequence || scene->count > VISION_PEOPLE_MAX)
        return false;
    if (state->generation != generation) *state = (VisionEvidence){.generation = generation};
    if (state->sequence >= scene->sequence) return false;
    VisionMonitorSnapshot *v = &state->view;
    if (scene->sequence != state->sequence + 1 || scene->sampled_ms < v->sample_ms) {
        vision_rules_reset(&state->rules);
        state->alarm_frames = state->alarm_flicker_mask = 0;
        v->same_source_fire_ms = 0;
    }
    state->sequence = scene->sequence;
    vision_rules_update(&state->rules, scene->sampled_ms, scene->regions, scene->count, candidate(scene) ? scene->temporal : 0.0f);
    v->state = VISION_ACTIVE;
    v->flame_available = v->enabled = 1;
    v->fall_available = scene->detector_ready;
    v->sample_ms = scene->sampled_ms;
    bool current = candidate(scene);
    if (!current) {
        state->alarm_frames = state->alarm_flicker_mask = 0;
        v->same_source_fire_ms = 0;
    }
    v->flame_confirmed = current && confirm(state, scene) && state->rules.flame_detected;
    if (v->flame_confirmed) v->same_source_fire_ms = scene->sampled_ms;
    ++v->frames;
    v->flame_motion_frames += scene->changed;
    v->flame_evidence_frames += scene->temporal > 0;
    v->flame_confirmed_frames += v->flame_confirmed;
    v->flame_candidate_percent = percent(scene->spatial);
    v->flame_evidence_percent = percent(scene->temporal);
    v->flame_alarm_frames = state->alarm_frames;
    v->flame_detected = state->rules.flame_detected;
    v->fall_suspected = scene->detector_ready && state->rules.fall_suspected;
    v->fall_confirmed = scene->detector_ready && state->rules.fall_confirmed;
    v->fall_percent = percent(state->rules.fall_score);
    return true;
}

static bool normalized(float value)
{
    return isfinite(value) && value >= 0 && value <= 1;
}

bool vision_evidence_event(VisionEvidence *state, uint64_t generation, const void *data, size_t bytes)
{
    /* The framework can deliver an unaligned copy after the camera changed
     * owners. Validate the complete sample before updating any history. */
    xiaotai_media_observation_t event;
    if (!state || !data || !generation || bytes != sizeof(event)) return false;
    memcpy(&event, data, sizeof(event));
    const uint32_t known = XIAOTAI_MEDIA_OBSERVATION_CONTINUOUS | XIAOTAI_MEDIA_OBSERVATION_CHANGED |
                           XIAOTAI_MEDIA_OBSERVATION_PERIODIC | XIAOTAI_MEDIA_OBSERVATION_REGIONS_READY;
    if (event.version != XIAOTAI_MEDIA_OBSERVATION_VERSION || event.bytes != bytes || event.reserved ||
        event.generation != generation || !event.sequence || (event.flags & ~known) ||
        event.count > XIAOTAI_MEDIA_REGION_MAX || event.count > VISION_PEOPLE_MAX ||
        !normalized(event.spatial) || !normalized(event.temporal)) return false;
    VisionSample v = {
        .generation = generation, .sequence = event.sequence, .sampled_ms = event.sampled_ms,
        .continuous = !!(event.flags & XIAOTAI_MEDIA_OBSERVATION_CONTINUOUS),
        .changed = !!(event.flags & XIAOTAI_MEDIA_OBSERVATION_CHANGED),
        .flicker = !!(event.flags & XIAOTAI_MEDIA_OBSERVATION_PERIODIC),
        .detector_ready = !!(event.flags & XIAOTAI_MEDIA_OBSERVATION_REGIONS_READY),
        .spatial = event.spatial, .temporal = event.temporal, .count = event.count
    };
    if (!v.detector_ready && v.count) return false;
    for (unsigned i = 0; i < XIAOTAI_MEDIA_REGION_MAX; ++i) {
        const xiaotai_media_region_t *p = &event.regions[i];
        if (i >= v.count) {
            static const xiaotai_media_region_t empty = {0};
            if (memcmp(p, &empty, sizeof(empty))) return false;
            continue;
        }
        if (!normalized(p->x0) || !normalized(p->x1) || p->x0 > p->x1 ||
            !normalized(p->y0) || !normalized(p->y1) || p->y0 > p->y1 || !normalized(p->score)) return false;
        v.regions[i] = (VisionBox){p->x0, p->y0, p->x1, p->y1, p->score};
    }
    return vision_evidence_record(state, generation, &v);
}
