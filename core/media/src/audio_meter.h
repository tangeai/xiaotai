// SPDX-License-Identifier: MIT
#pragma once
#include "pipeline.h"

static void measure(media_energy_t *energy, uint64_t *count, uint16_t *rms, const int16_t *pcm, size_t n)
{
    if (n > UINT64_MAX - *count) n = UINT64_MAX - *count;
    if (!n) return;
    uint64_t sum = 0;
    for (size_t i = 0; i < n; i++)
        sum += (int32_t)pcm[i] * pcm[i];
    *count += n;
    energy->low += sum;
    energy->high += energy->low < sum;
    uint32_t root = 0;
    for (uint32_t bit = 32768; bit; bit >>= 1) {
        uint64_t candidate = root + bit;
        uint64_t square = candidate * candidate;
        uint64_t lower = square * (uint32_t)*count;
        uint64_t upper = square * (*count >> 32) + (lower >> 32);
        uint64_t low = (upper << 32) | (uint32_t)lower;
        if ((upper >> 32) < energy->high || ((upper >> 32) == energy->high && low <= energy->low)) root += bit;
    }
    *rms = (uint16_t)root;
}
