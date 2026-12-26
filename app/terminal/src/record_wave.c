// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/record_wave.h"

enum { INTERVAL_MS = 240, MARK_SPACING = 8 };

bool xt_wave_mark(unsigned column, unsigned phase)
{
    return (column + phase) % MARK_SPACING == 0;
}

bool xt_wave_update(xt_wave_t *graph, const rec_view_t *view, xt_wave_damage_t *damage)
{
    uint32_t fresh = view->wave_tick - graph->seen;
    if (!fresh || view->state != REC_CAPTURING) return false;
    uint32_t now = view->elapsed_ms;
    if (graph->started && ((int32_t)(now - graph->next_ms) < 0 ||
                           now - graph->at_ms < INTERVAL_MS * 2U / 3U)) return false;

    /* Keep the highest fresh peak, including when a slow write delayed this draw. */
    if (fresh > REC_BARS) fresh = REC_BARS;
    unsigned peak = 0;
    for (unsigned i = REC_BARS - fresh; i < REC_BARS; ++i)
        if (view->wave[i] > peak) peak = view->wave[i];
    graph->seen = view->wave_tick;
    graph->at_ms = now;
    if (!graph->started || now - graph->next_ms >= INTERVAL_MS) graph->next_ms = now;
    graph->next_ms += INTERVAL_MS;
    graph->started = true;

    /* A silent frame advances the baseline marks but never invents sound. */
    unsigned previous_phase = graph->phase;
    graph->phase = (graph->phase + 1U) % MARK_SPACING;
    unsigned tail = ((peak > 100U ? 100U : peak) * 24U + 50U) / 100U;
    *damage = (xt_wave_damage_t){.first = REC_VISIBLE_BARS};
    for (unsigned i = 0; i < REC_VISIBLE_BARS; ++i) {
        unsigned before = graph->height[i];
        unsigned after = i + 1U < REC_VISIBLE_BARS ? graph->height[i + 1U] : tail;
        if (after == before && (after || xt_wave_mark(i, previous_phase) == xt_wave_mark(i, graph->phase)))
            continue;
        graph->height[i] = (uint8_t)after;
        if (damage->first > i) damage->first = i;
        damage->last = i;
        if (damage->extent < before) damage->extent = before;
        if (damage->extent < after) damage->extent = after;
    }
    return damage->first < REC_VISIBLE_BARS;
}
