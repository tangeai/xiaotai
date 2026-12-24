// SPDX-License-Identifier: MIT
#include "vision_flame.h"

#include <stddef.h>
#include <string.h>

typedef struct {
    unsigned area, left, right, top, bottom, core, overlap, brighter, darker;
} WarmRegion;

static unsigned difference(unsigned a, unsigned b)
{
    return a > b ? a - b : b - a;
}

static void sample_frame(const uint8_t *rgb, unsigned width, unsigned height,
                         uint8_t *intensity, uint8_t *warm)
{
    for (unsigned y = 0; y < VISION_FLAME_ROWS; ++y) {
        unsigned source_y = (2 * y + 1) * height / (2 * VISION_FLAME_ROWS);
        for (unsigned x = 0; x < VISION_FLAME_COLUMNS; ++x) {
            unsigned source_x = (2 * x + 1) * width / (2 * VISION_FLAME_COLUMNS);
            const uint8_t *pixel = rgb + 3 * ((size_t)source_y * width + source_x);
            unsigned r = pixel[0], g = pixel[1], b = pixel[2];
            unsigned i = y * VISION_FLAME_COLUMNS + x;
            intensity[i] = (uint8_t)((r + 2 * g + b) / 4);
            warm[i] = 0;
            if (r >= 185 && g >= 80 && r >= g + 15 && r >= b + 65 && g >= b + 15)
                warm[i] = (uint8_t)(r >= 220 && g >= 140 ? 2 : 1);
        }
    }
}

static void visit(unsigned cell, const uint8_t *warm, uint8_t *seen,
                  uint16_t *pending, unsigned *count)
{
    if (warm[cell] && !seen[cell]) {
        seen[cell] = 1;
        pending[(*count)++] = (uint16_t)cell;
    }
}

static void add_warm_cell(WarmRegion *region, unsigned i, const uint8_t *warm,
                          const uint8_t *intensity, const VisionFlame *previous)
{
    unsigned x = i % VISION_FLAME_COLUMNS, y = i / VISION_FLAME_COLUMNS;
    ++region->area;
    region->core += warm[i] == 2;
    if (x < region->left) region->left = x;
    if (x > region->right) region->right = x;
    if (y < region->top) region->top = y;
    if (y > region->bottom) region->bottom = y;
    if (previous->warm[i]) {
        ++region->overlap;
        region->brighter += intensity[i] >= previous->intensity[i] + 15u;
        region->darker += previous->intensity[i] >= intensity[i] + 15u;
    }
}

static WarmRegion warm_region(unsigned start, const uint8_t *warm,
                              const uint8_t *intensity, uint8_t *seen,
                              const VisionFlame *previous)
{
    WarmRegion region = {.left = VISION_FLAME_COLUMNS, .top = VISION_FLAME_ROWS};
    uint16_t pending[VISION_FLAME_CELLS];
    unsigned count = 0;
    visit(start, warm, seen, pending, &count);
    while (count) {
        unsigned i = pending[--count];
        unsigned x = i % VISION_FLAME_COLUMNS, y = i / VISION_FLAME_COLUMNS;
        add_warm_cell(&region, i, warm, intensity, previous);
        if (x) visit(i - 1, warm, seen, pending, &count);
        if (x + 1 < VISION_FLAME_COLUMNS) visit(i + 1, warm, seen, pending, &count);
        if (y) visit(i - VISION_FLAME_COLUMNS, warm, seen, pending, &count);
        if (y + 1 < VISION_FLAME_ROWS) visit(i + VISION_FLAME_COLUMNS, warm, seen, pending, &count);
    }
    return region;
}

static float spatial_score(const WarmRegion *region)
{
    if (!region->area) return 0.0f;
    unsigned outer = region->area - region->core;
    unsigned minority = region->core < outer ? region->core : outer;
    float extent = (float)region->area / (float)(region->area + 24u);
    float balance = (float)(2u * minority) / (float)region->area;
    return 0.7f * extent + 0.3f * balance;
}

typedef struct {
    unsigned samples;
    unsigned changed;
} WarmDifference;

static WarmDifference warm_difference(const VisionFlame *previous, const uint8_t *warm,
                                       const uint8_t *intensity, int dx, int dy)
{
    WarmDifference result = {0};
    int first_x = dx < 0 ? -dx : 0;
    int first_y = dy < 0 ? -dy : 0;
    int last_x = (int)VISION_FLAME_COLUMNS - (dx > 0 ? dx : 0);
    int last_y = (int)VISION_FLAME_ROWS - (dy > 0 ? dy : 0);
    for (int y = first_y; y < last_y; ++y) {
        for (int x = first_x + ((y + first_x) & 1); x < last_x; x += 2) {
            unsigned i = y * VISION_FLAME_COLUMNS + x;
            unsigned j = (y + dy) * VISION_FLAME_COLUMNS + x + dx;
            if (!warm[i] && !previous->warm[j]) continue;
            ++result.samples;
            result.changed += !warm[i] || !previous->warm[j] ||
                              difference(intensity[i], previous->intensity[j]) >= 12;
        }
    }
    return result;
}

static int rigid_shift(const VisionFlame *previous, const WarmRegion *current,
                       const uint8_t *warm, const uint8_t *intensity)
{
    WarmDifference fixed = warm_difference(previous, warm, intensity, 0, 0);
    if (!fixed.changed) return 0;
    int move_x = ((int)(previous->left + previous->right) -
                  (int)(current->left + current->right)) / 2;
    int move_y = ((int)(previous->top + previous->bottom) -
                  (int)(current->top + current->bottom)) / 2;
    const int x_center[] = {0, move_x};
    const int y_center[] = {0, move_y};
    unsigned windows = move_x < -4 || move_x > 4 || move_y < -4 || move_y > 4 ? 2u : 1u;
    /* Test small movements on each axis. For larger motion, also check near
     * the displacement of the warm region's bounding box. */
    for (unsigned window = 0; window < windows; ++window) {
        int radius = window ? 1 : 4;
        for (int dy = y_center[window] - radius; dy <= y_center[window] + radius; ++dy) {
            for (int dx = x_center[window] - radius; dx <= x_center[window] + radius; ++dx) {
                if (!dx && !dy) continue;
                WarmDifference shifted = warm_difference(previous, warm, intensity, dx, dy);
                /* Resolving a shift shrinks the union of the two masks.
                 * Their unshifted overlap has already covered both masks by at least half. */
                if (shifted.samples * 3u >= fixed.samples * 2u &&
                    shifted.changed * 4u * fixed.samples < fixed.changed * shifted.samples)
                    return 1;
            }
        }
    }
    return 0;
}

static unsigned broad_activity(const WarmRegion *region)
{
    /* A close fire can split across several regions as the flames flicker.
     * Require persistent overlap and opposing changes inside that overlap. */
    if (region->brighter * 10u < region->overlap ||
        region->darker * 10u < region->overlap)
        return 0;
    return region->brighter + region->darker;
}

static int known_source(const VisionFlame *previous, const WarmRegion *region)
{
    if (!previous->area || region->overlap < 2 ||
        2 * region->overlap < region->area || 2 * region->overlap < previous->area)
        return 0;
    return difference(region->left + region->right, previous->left + previous->right) <= 3 &&
           difference(region->top + region->bottom, previous->top + previous->bottom) <= 3;
}

static int local_translation(const VisionFlame *previous, const WarmRegion *region,
                             const uint8_t *warm, const uint8_t *intensity)
{
    int dx = (int)previous->left - (int)region->left;
    int dy = (int)previous->top - (int)region->top;
    if ((!dx && !dy) || previous->right - previous->left != region->right - region->left ||
        previous->bottom - previous->top != region->bottom - region->top)
        return 0;

    /* A patterned surface can produce opposing brightness changes when moved.
     * Align just this region so unrelated warm objects cannot hide its motion. */
    unsigned fixed = 0, shifted = 0;
    for (unsigned y = region->top; y <= region->bottom; ++y) {
        for (unsigned x = region->left; x <= region->right; ++x) {
            unsigned i = y * VISION_FLAME_COLUMNS + x;
            if (!warm[i]) continue;
            unsigned j = ((int)y + dy) * VISION_FLAME_COLUMNS + ((int)x + dx);
            fixed += !previous->warm[i] || difference(intensity[i], previous->intensity[i]) >= 12u;
            shifted += !previous->warm[j] || difference(intensity[i], previous->intensity[j]) >= 12u;
        }
    }
    return shifted * 4u < fixed;
}

static unsigned local_activity(const VisionFlame *previous, const WarmRegion *region)
{
    unsigned overlapping = region->overlap < previous->area ? region->overlap : previous->area;
    unsigned shape_change = previous->area + region->area - 2 * overlapping;
    /* A uniform translation of a warm object can affect both edges. Require
     * a stationary center, changing size, or opposing brightness changes. */
    int changes_shape = previous->area != region->area ||
        previous->right - previous->left != region->right - region->left ||
        previous->bottom - previous->top != region->bottom - region->top ||
        (previous->left + previous->right == region->left + region->right &&
         previous->top + previous->bottom == region->top + region->bottom);
    if (!changes_shape || shape_change < 2) shape_change = 0;
    unsigned flicker = region->brighter && region->darker ?
                       region->brighter + region->darker : 0;
    return shape_change + flicker;
}

void vision_flame_reset(VisionFlame *flame)
{
    *flame = (VisionFlame){0};
}

float vision_flame_update(VisionFlame *flame, const uint8_t *rgb,
                          unsigned width, unsigned height)
{
    if (!rgb || width < VISION_FLAME_COLUMNS || width > 4096 ||
        height < VISION_FLAME_ROWS || height > 4096) {
        vision_flame_reset(flame);
        return 0.0f;
    }

    if (flame->width != width || flame->height != height) vision_flame_reset(flame);
    uint8_t intensity[VISION_FLAME_CELLS], warm[VISION_FLAME_CELLS];
    uint8_t seen[VISION_FLAME_CELLS] = {0};
    sample_frame(rgb, width, height, intensity, warm);
    unsigned changed = 0, background = 0;
    WarmRegion broad = {.left = VISION_FLAME_COLUMNS, .top = VISION_FLAME_ROWS};
    for (unsigned i = 0; i < VISION_FLAME_CELLS; ++i) {
        if (warm[i]) add_warm_cell(&broad, i, warm, intensity, flame);
        /* Ignore the fire region and pixels that are black in both frames.
         * Neither fire flicker nor black image borders describe camera motion. */
        if (warm[i] || flame->warm[i] || (intensity[i] <= 16 && flame->intensity[i] <= 16))
            continue;
        ++background;
        changed += difference(intensity[i], flame->intensity[i]) >= 24;
    }
    int enough_background = background >= VISION_FLAME_CELLS / 8;
    int continuous = flame->width && (!enough_background || changed <= background / 4);

    WarmRegion best = {0};
    int matched = 0;
    for (unsigned i = 0; i < VISION_FLAME_CELLS; ++i) {
        if (!warm[i] || seen[i]) continue;
        WarmRegion region = warm_region(i, warm, intensity, seen, flame);
        if (region.area < 4 ||
            region.left == region.right || region.top == region.bottom ||
            !region.core || region.core == region.area) continue;
        int same = continuous && !flame->broad && known_source(flame, &region);
        if (same > matched || (same == matched && region.area > best.area)) {
            best = region;
            matched = same;
        }
    }

    int use_broad = broad.area >= VISION_FLAME_CELLS / 10 &&
        broad.core >= broad.area / 10 && broad.area - broad.core >= broad.area / 10;
    unsigned activity = matched ? local_activity(flame, &best) : 0;
    int same_source = matched;
    if (use_broad) {
        best = broad;
        same_source = continuous && flame->broad &&
                      2u * best.overlap >= flame->area && 2u * best.overlap >= best.area;
        activity = same_source ? broad_activity(&best) : 0;
        if (activity && rigid_shift(flame, &best, warm, intensity)) {
            activity = 0;
            same_source = 0;
        }
        matched = activity != 0;
    } else if (activity && local_translation(flame, &best, warm, intensity)) {
        matched = 0;
        same_source = 0;
        activity = 0;
    }
    flame->alarm_same_source = same_source;
    /* A warm object's edges can grow or shrink without any internal flicker. */
    flame->alarm_flicker = activity && best.brighter && best.darker &&
        best.brighter * 100u >= 5u * best.overlap &&
        best.darker * 100u >= 5u * best.overlap;
    flame->broad = use_broad;
    flame->candidate_score = spatial_score(&best);
    flame->activity = matched ? ((flame->activity << 1) | (activity != 0)) & 7u : 0;
    flame->width = width;
    flame->height = height;
    flame->area = best.area;
    flame->left = best.left;
    flame->right = best.right;
    flame->top = best.top;
    flame->bottom = best.bottom;
    memcpy(flame->intensity, intensity, sizeof(intensity));
    memcpy(flame->warm, warm, sizeof(warm));

    /* At least two of the last three comparisons must show local activity. */
    if (flame->activity < 3u || flame->activity == 4u) return 0.0f;
    unsigned strength = activity > 8 ? 8 : activity;
    return 0.60f + 0.40f * (float)strength / 8.0f;
}

int vision_flame_confirm_alarm(VisionFlame *flame, uint64_t now_ms)
{
    enum { ALARM_FRAMES = 5, ALARM_DURATION_MS = 1000, ALARM_GAP_MS = 750, ALARM_WINDOW_MS = 2000 };
    uint64_t *hits = flame->alarm_hits;
    unsigned count = flame->alarm_frames;
    unsigned flicker = flame->alarm_flicker_mask;
    if (!flame->alarm_same_source ||
        (count && (now_ms < hits[count - 1] || now_ms - hits[count - 1] > ALARM_GAP_MS)))
        count = flicker = 0;

    /* Quiet samples can separate changes in the same region. They can keep
     * their recent history but can never supply a new hit or trigger a call. */
    int fresh = flame->alarm_same_source && (flame->activity & 1u);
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
        if (flame->alarm_flicker) flicker |= 1u << count;
        hits[count++] = now_ms;
    }
    flame->alarm_flicker_mask = flicker;
    flame->alarm_frames = count;
    return append && count >= ALARM_FRAMES && now_ms - hits[0] >= ALARM_DURATION_MS &&
           (flicker & (flicker - 1u)); /* At least two hits show opposing changes. */
}
