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
        ++region.area;
        region.core += warm[i] == 2;
        if (x < region.left) region.left = x;
        if (x > region.right) region.right = x;
        if (y < region.top) region.top = y;
        if (y > region.bottom) region.bottom = y;
        if (previous->warm[i]) {
            ++region.overlap;
            region.brighter += intensity[i] >= previous->intensity[i] + 15u;
            region.darker += previous->intensity[i] >= intensity[i] + 15u;
        }
        if (x) visit(i - 1, warm, seen, pending, &count);
        if (x + 1 < VISION_FLAME_COLUMNS) visit(i + 1, warm, seen, pending, &count);
        if (y) visit(i - VISION_FLAME_COLUMNS, warm, seen, pending, &count);
        if (y + 1 < VISION_FLAME_ROWS) visit(i + VISION_FLAME_COLUMNS, warm, seen, pending, &count);
    }
    return region;
}

static int known_source(const VisionFlame *previous, const WarmRegion *region)
{
    if (!previous->area || region->overlap < 2 ||
        2 * region->overlap < region->area || 2 * region->overlap < previous->area)
        return 0;
    return difference(region->left + region->right, previous->left + previous->right) <= 3 &&
           difference(region->top + region->bottom, previous->top + previous->bottom) <= 3;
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
    unsigned changed = 0;
    for (unsigned i = 0; i < VISION_FLAME_CELLS; ++i)
        changed += difference(intensity[i], flame->intensity[i]) >= 24;
    int continuous = flame->width && changed <= VISION_FLAME_CELLS / 4;

    WarmRegion best = {0};
    int matched = 0;
    for (unsigned i = 0; i < VISION_FLAME_CELLS; ++i) {
        if (!warm[i] || seen[i]) continue;
        WarmRegion region = warm_region(i, warm, intensity, seen, flame);
        if (region.area < 4 || region.area > VISION_FLAME_CELLS / 6 ||
            region.left == region.right || region.top == region.bottom ||
            !region.core || region.core == region.area) continue;
        int same = continuous && known_source(flame, &region);
        if (same > matched || (same == matched && region.area > best.area)) {
            best = region;
            matched = same;
        }
    }

    unsigned activity = matched ? local_activity(flame, &best) : 0;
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
