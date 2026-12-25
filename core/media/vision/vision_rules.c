// SPDX-License-Identifier: MIT
#include "vision_rules.h"

enum {
    TRACK_GAP_MS = 700,
    FALL_TRACK_GAP_MS = 1050,
    UPRIGHT_CONFIRM_MS = 200,
    UPRIGHT_CONFIRM_FRAMES = 2,
    FALL_TRANSITION_MS = 900,
    DESCENT_TO_LOW_MS = 750,
    DESCENT_WITH_GAP_MS = 1250,
    FALL_CONFIRM_MS = 800,
    FALL_CONFIRM_FRAMES = 3,
    FALL_STRONG_MS = 1200,
    FALL_STRONG_FRAMES = 5,
    FALL_STRONG_FRAME_GAP_MS = 375,
    FLAME_CONFIRM_MS = 350,
    FLAME_CONFIRM_FRAMES = 3,
    FLAME_MISS_MS = 500
};

static float minimum(float a, float b) { return a < b ? a : b; }
static float maximum(float a, float b) { return a > b ? a : b; }
static float magnitude(float value) { return maximum(value, -value); }
static float width(VisionBox box) { return box.x1 - box.x0; }
static float height(VisionBox box) { return box.y1 - box.y0; }
static float center_x(VisionBox box) { return (box.x0 + box.x1) * 0.5f; }
static float center_y(VisionBox box) { return (box.y0 + box.y1) * 0.5f; }

static int valid_person(VisionBox box)
{
    return box.score >= 0.30f && box.score <= 1.0f &&
           box.x0 >= 0.0f && box.y0 >= 0.0f && box.x1 <= 1.0f && box.y1 <= 1.0f &&
           width(box) >= 0.015f && height(box) >= 0.04f;
}

static int whole_body(VisionBox box)
{
    return box.x0 >= 0.01f && box.y0 >= 0.01f &&
           box.x1 <= 0.99f && box.y1 <= 0.99f;
}

static float association(VisionBox previous, VisionBox current)
{
    float common_w = maximum(0.0f, minimum(previous.x1, current.x1) - maximum(previous.x0, current.x0));
    float common_h = maximum(0.0f, minimum(previous.y1, current.y1) - maximum(previous.y0, current.y0));
    float common = common_w * common_h;
    float area = width(previous) * height(previous) + width(current) * height(current);
    float overlap = common / (area - common);
    float scale = maximum(height(previous), height(current));
    float dx = magnitude(center_x(previous) - center_x(current)) / scale;
    float dy = magnitude(center_y(previous) - center_y(current)) / scale;
    if (dx > 0.45f || dy > 0.65f || (overlap < 0.07f && (dx > 0.30f || dy > 0.40f))) return 0.0f;
    return 0.7f * overlap + 0.3f * (1.0f - 0.5f * (dx / 0.45f + dy / 0.65f));
}

static void update_flame(VisionRules *rules, uint64_t now, float confidence)
{
    rules->flame_score = confidence >= 0.0f && confidence <= 1.0f ? confidence : 0.0f;
    if (rules->flame_frames && now - rules->flame_seen_ms > FLAME_MISS_MS) {
        rules->flame_frames = 0;
        rules->flame_detected = 0;
    }
    /* A small hysteresis avoids chattering once a flame has been detected. */
    if (rules->flame_score < (rules->flame_detected ? 0.40f : 0.55f)) {
        if (!rules->flame_detected) rules->flame_frames = 0;
        return;
    }
    if (!rules->flame_frames) rules->flame_since_ms = now;
    if (rules->flame_frames < FLAME_CONFIRM_FRAMES) ++rules->flame_frames;
    rules->flame_seen_ms = now;
    if (rules->flame_frames >= FLAME_CONFIRM_FRAMES &&
        now - rules->flame_since_ms >= FLAME_CONFIRM_MS)
        rules->flame_detected = 1;
}

static int stable_pose(VisionBox reference, VisionBox box)
{
    float base_h = height(reference);
    return magnitude(center_y(box) - center_y(reference)) <= 0.16f * base_h &&
           height(box) >= 0.82f * base_h && height(box) <= 1.22f * base_h;
}

static void remember_upright(VisionTrack *track, VisionBox box, uint64_t now)
{
    if (!track->upright_frames || now - track->upright_ms > TRACK_GAP_MS ||
        !stable_pose(track->upright_box, box)) {
        track->upright_box = box;
        track->upright_since_ms = now;
        track->upright_frames = 1;
    } else {
        VisionBox *base = &track->upright_box;
        base->x0 += 0.20f * (box.x0 - base->x0);
        base->y0 += 0.20f * (box.y0 - base->y0);
        base->x1 += 0.20f * (box.x1 - base->x1);
        base->y1 += 0.20f * (box.y1 - base->y1);
        if (track->upright_frames < UPRIGHT_CONFIRM_FRAMES) ++track->upright_frames;
    }
    track->upright_ms = now;
}

static int descending_pose(VisionBox reference, VisionBox box)
{
    float base_h = height(reference);
    float drop = center_y(box) - center_y(reference);
    float current_h = height(box), current_w = width(box);
    return (drop >= 0.18f * base_h && current_h <= 0.80f * base_h) ||
           (drop >= 0.14f * base_h && current_h <= 0.82f * base_h &&
            current_w >= 0.70f * current_h &&
            current_w * base_h >= 1.40f * width(reference) * current_h);
}

static int low_pose(VisionBox reference, VisionBox box, int holding)
{
    float base_h = height(reference), base_w = width(reference);
    float current_h = height(box), current_w = width(box);
    return center_y(box) - center_y(reference) >= 0.25f * base_h &&
           current_h <= 0.72f * base_h &&
           current_w >= (holding ? 0.85f : 0.92f) * base_w &&
           current_w >= (holding ? 0.74f : 0.80f) * current_h &&
           current_w * base_h >= 1.55f * base_w * current_h;
}

static int can_bridge_gap(const VisionTrack *track)
{
    return track->descent_observed || track->low_frames >= 2;
}

static float person_match(const VisionTrack *track, VisionBox box)
{
    float score = association(track->last_box, box);
    if (score > 0.0f && !track->missed && box.score >= 0.35f) return score;
    if (!can_bridge_gap(track)) return box.score >= 0.35f ? score : 0.0f;

    /* A prone box can be wider and much shorter than the last visible box.
     * Retain a falling track only when the returning box lies over the same floor area. */
    VisionBox previous = track->last_box;
    float common_w = minimum(previous.x1, box.x1) - maximum(previous.x0, box.x0);
    float base_h = height(track->upright_box);
    if (!whole_body(box) || !low_pose(track->upright_box, box, track->low_frames != 0) ||
        common_w < 0.45f * minimum(width(previous), width(box)) ||
        magnitude(previous.y1 - box.y1) > 0.20f * base_h ||
        magnitude(center_x(previous) - center_x(box)) > 0.40f * base_h)
        return track->missed ? 0.0f : (box.score >= 0.35f ? score : 0.0f);
    return maximum(score, 0.25f * common_w / minimum(width(previous), width(box)));
}

static void update_fall_confirmation(VisionTrack *track, VisionBox previous, VisionBox box,
                                     uint64_t now, uint64_t seen_ms, int missed)
{
    float base_h = height(track->upright_box);
    int strong = box.score >= 0.40f && width(box) >= 0.95f * height(box) &&
                 center_y(box) - center_y(track->upright_box) >= 0.29f * base_h &&
                 height(box) <= 0.68f * base_h;
    if (!strong) {
        track->strong_low_frames = 0;
        track->fall_confirmed = 0;
        return;
    }
    if (!track->strong_low_frames || missed || now - seen_ms > FALL_STRONG_FRAME_GAP_MS ||
        !stable_pose(previous, box) || magnitude(center_x(previous) - center_x(box)) > 0.15f * base_h) {
        track->strong_low_since_ms = now;
        track->strong_low_frames = 1;
    } else if (track->strong_low_frames < FALL_STRONG_FRAMES) {
        ++track->strong_low_frames;
    }
    track->fall_confirmed = track->strong_low_frames >= FALL_STRONG_FRAMES &&
                            now - track->strong_low_since_ms >= FALL_STRONG_MS;
}

static void observe_person(VisionTrack *track, VisionBox box, uint64_t now)
{
    VisionBox previous = track->last_box;
    uint64_t seen_ms = track->seen_ms;
    int missed = track->missed;
    track->active = 1;
    track->last_box = box;
    track->seen_ms = now;
    track->missed = 0;
    int upright_confirmed = track->upright_frames >= UPRIGHT_CONFIRM_FRAMES &&
                            track->upright_ms - track->upright_since_ms >= UPRIGHT_CONFIRM_MS;
    int recent_upright = upright_confirmed && now - track->upright_ms <= FALL_TRANSITION_MS;
    int visible = whole_body(box);
    int drop = visible && recent_upright && descending_pose(track->upright_box, box);
    int low = visible && low_pose(track->upright_box, box, track->low_frames != 0);
    if (!track->descending && !track->low_frames && drop) {
        track->descending = 1;
        track->descent_observed = !low;
        track->descent_ms = now;
    }
    if (track->descending && !track->low_frames &&
        (!visible || !descending_pose(track->upright_box, box) ||
         now - track->descent_ms > (missed && track->descent_observed && low ?
                                    DESCENT_WITH_GAP_MS : DESCENT_TO_LOW_MS))) {
        track->descending = 0;
        track->descent_observed = 0;
        track->upright_frames = 0;
        recent_upright = 0;
    }
    if ((track->descending || track->low_frames) && low) {
        if (!track->low_frames) track->low_since_ms = now;
        if (track->low_frames < FALL_CONFIRM_FRAMES) ++track->low_frames;
        uint64_t low_ms = now - track->low_since_ms;
        float drop_ratio = (center_y(box) - center_y(track->upright_box)) / height(track->upright_box);
        float duration = minimum(1.0f, (float)low_ms / FALL_CONFIRM_MS);
        track->fall_score = 0.60f * minimum(1.0f, drop_ratio / 0.40f) + 0.40f * duration;
        if (track->low_frames >= FALL_CONFIRM_FRAMES && low_ms >= FALL_CONFIRM_MS)
            track->fall_suspected = 1;
        update_fall_confirmation(track, previous, box, now, seen_ms, missed);
        return;
    }

    if (track->low_frames) {
        track->upright_frames = 0;
        track->low_frames = 0;
        track->descending = 0;
        track->descent_observed = 0;
        recent_upright = 0;
    }
    track->strong_low_frames = 0;
    track->fall_confirmed = 0;
    track->fall_score = 0.0f;
    track->fall_suspected = 0;
    /* A shrinking standing box may be the first instant of a fall. Keep
     * the stable reference briefly instead of relearning a lower baseline. */
    if (!track->descending && visible && box.score >= 0.35f && height(box) >= 0.12f &&
        width(box) <= 0.70f * height(box) &&
        (!recent_upright || stable_pose(track->upright_box, box)))
        remember_upright(track, box, now);
}

static void update_people(VisionRules *rules, uint64_t now, const VisionBox *people,
                          size_t count)
{
    float matches[VISION_RULES_MAX_TRACKS][VISION_RULES_MAX_BOXES] = {{0}};
    int used_track[VISION_RULES_MAX_TRACKS] = {0};
    int ambiguous_track[VISION_RULES_MAX_TRACKS] = {0};
    int used_box[VISION_RULES_MAX_BOXES] = {0};
    for (size_t i = 0; i < VISION_RULES_MAX_TRACKS; ++i) {
        VisionTrack *track = &rules->tracks[i];
        if (!track->active) continue;
        unsigned max_gap = !track->fall_suspected && can_bridge_gap(track) ? FALL_TRACK_GAP_MS : TRACK_GAP_MS;
        if (now - track->seen_ms > max_gap) {
            *track = (VisionTrack){0};
            continue;
        }
        for (size_t j = 0; j < count; ++j)
            if (valid_person(people[j])) matches[i][j] = person_match(track, people[j]);
    }

    /* Equally plausible overlapping tracks do not establish an identity. */
    for (size_t j = 0; j < count; ++j) {
        float best = 0.0f, next = 0.0f;
        for (size_t i = 0; i < VISION_RULES_MAX_TRACKS; ++i) {
            float score = matches[i][j];
            if (score > best) {
                next = best;
                best = score;
            } else if (score > next) {
                next = score;
            }
        }
        if (next > 0.0f && best - next < 0.05f) {
            used_box[j] = 1;
            for (size_t i = 0; i < VISION_RULES_MAX_TRACKS; ++i)
                if (matches[i][j] > 0.0f && best - matches[i][j] < 0.05f)
                    ambiguous_track[i] = 1;
        }
    }

    for (size_t pair = 0; pair < VISION_RULES_MAX_TRACKS; ++pair) {
        float best = 0.0f;
        size_t track_index = 0, box_index = 0;
        for (size_t i = 0; i < VISION_RULES_MAX_TRACKS; ++i) {
            if (used_track[i]) continue;
            for (size_t j = 0; j < count; ++j) {
                if (!used_box[j] && matches[i][j] > best) {
                    best = matches[i][j];
                    track_index = i;
                    box_index = j;
                }
            }
        }
        if (best == 0.0f) break;
        used_track[track_index] = used_box[box_index] = 1;
        observe_person(&rules->tracks[track_index], people[box_index], now);
    }

    for (size_t j = 0, i = 0; j < count && i < VISION_RULES_MAX_TRACKS; ++j) {
        if (used_box[j] || people[j].score < 0.35f || !valid_person(people[j])) continue;
        while (i < VISION_RULES_MAX_TRACKS && rules->tracks[i].active) ++i;
        if (i < VISION_RULES_MAX_TRACKS) {
            used_track[i] = 1;
            observe_person(&rules->tracks[i], people[j], now);
            ++i;
        }
    }

    rules->fall_score = 0.0f;
    rules->fall_suspected = 0;
    rules->fall_confirmed = 0;
    for (size_t i = 0; i < VISION_RULES_MAX_TRACKS; ++i) {
        VisionTrack *track = &rules->tracks[i];
        if (ambiguous_track[i] || !used_track[i]) {
            track->strong_low_frames = 0;
            track->fall_confirmed = 0;
        }
        if (!used_track[i] && track->active) {
            track->missed = 1;
            if (ambiguous_track[i] || !can_bridge_gap(track)) {
                track->upright_frames = 0;
                track->low_frames = 0;
                track->descending = 0;
                track->descent_observed = 0;
                track->fall_suspected = 0;
                track->fall_score = 0.0f;
            }
        }
        rules->fall_score = maximum(rules->fall_score, track->fall_score);
        rules->fall_suspected |= track->fall_suspected;
        rules->fall_confirmed |= track->fall_confirmed;
    }
}

void vision_rules_reset(VisionRules *rules)
{
    *rules = (VisionRules){0};
}

void vision_rules_update(VisionRules *rules, uint64_t now_ms,
                         const VisionBox *people, size_t count,
                         float flame_confidence)
{
    if (rules->has_time) {
        if (now_ms < rules->last_ms) vision_rules_reset(rules);
        else if (now_ms == rules->last_ms) return;
    }
    rules->has_time = 1;
    rules->last_ms = now_ms;
    if (!people) count = 0;
    if (count > VISION_RULES_MAX_BOXES) count = VISION_RULES_MAX_BOXES;
    update_flame(rules, now_ms, flame_confidence);
    update_people(rules, now_ms, people, count);
}
