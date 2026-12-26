// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/terminal/record_view.h"

/* One instance per visible graph. The renderer redraws only the changed area. */
typedef struct {
    uint32_t seen, at_ms, next_ms;
    unsigned phase;
    uint8_t height[REC_VISIBLE_BARS];
    bool started;
} xt_wave_t;

typedef struct { unsigned first, last, extent; } xt_wave_damage_t;

bool xt_wave_mark(unsigned column, unsigned phase);
bool xt_wave_update(xt_wave_t *graph, const rec_view_t *view, xt_wave_damage_t *damage);
