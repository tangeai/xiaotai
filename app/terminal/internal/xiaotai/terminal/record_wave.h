// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { XT_WAVE_COLUMNS = 44 };

/* The samples are borrowed from a single snapshot for one draw only. */
typedef struct {
    const uint8_t *wave;
    uint32_t count, wave_tick, elapsed_ms;
    bool recording;
} xt_wave_samples_t;

/* One instance per visible graph. The renderer redraws only the changed area. */
typedef struct {
    uint32_t seen, at_ms, next_ms;
    unsigned phase;
    uint8_t height[XT_WAVE_COLUMNS];
    bool started;
} xt_wave_t;

typedef struct { unsigned first, last, extent; } xt_wave_damage_t;

bool xt_wave_mark(unsigned column, unsigned phase);
bool xt_wave_update(xt_wave_t *graph, const xt_wave_samples_t *view, xt_wave_damage_t *damage);
