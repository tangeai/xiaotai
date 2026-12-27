// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/record_wave.h"

enum { INTERVAL_MS = 240, MARK_SPACING = 8 };

bool xt_wave_mark(unsigned column, unsigned phase)
{
    return (column + phase) % MARK_SPACING == 0;
}

bool xt_wave_update(xt_wave_t *graph, const xt_wave_samples_t *view, xt_wave_damage_t *damage)
{
    uint32_t fresh = view->wave_tick - graph->seen;
    if (!fresh || !view->recording || !view->wave || !view->count) return false;
    uint32_t now = view->elapsed_ms;
    if (graph->started && ((int32_t)(now - graph->next_ms) < 0 ||
                           now - graph->at_ms < INTERVAL_MS * 2U / 3U)) return false;

    /* Keep the highest fresh peak, including when a slow write delayed this draw. */
    if (fresh > view->count) fresh = view->count;
    unsigned peak = 0;
    for (unsigned i = view->count - fresh; i < view->count; ++i)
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
    *damage = (xt_wave_damage_t){.first = XT_WAVE_COLUMNS};
    for (unsigned i = 0; i < XT_WAVE_COLUMNS; ++i) {
        unsigned before = graph->height[i];
        unsigned after = i + 1U < XT_WAVE_COLUMNS ? graph->height[i + 1U] : tail;
        if (after == before && (after || xt_wave_mark(i, previous_phase) == xt_wave_mark(i, graph->phase)))
            continue;
        graph->height[i] = (uint8_t)after;
        if (damage->first > i) damage->first = i;
        damage->last = i;
        if (damage->extent < before) damage->extent = before;
        if (damage->extent < after) damage->extent = after;
    }
    return damage->first < XT_WAVE_COLUMNS;
}
