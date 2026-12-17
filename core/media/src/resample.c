// SPDX-License-Identifier: MIT
/* 2:1 sample-rate converters (xiaotai/media.h), unchanged from 2.x
 * sdk/xiaotai_media/src/resample.c (the 48 kHz converter and the flush of the
 * interpolator are left there). Fixed point: Q15 for the decimator, Q20 for
 * the interpolator, accumulated in 64 bits; outputs saturate at 16 bits. */
#include <string.h>

#include "xiaotai/media.h"

/* Symmetric rounding of a fixed-point accumulator by shift bits, saturated. */
static int16_t round_shift(int64_t value, unsigned shift, uint32_t *clipped)
{
    const int64_t half = (int64_t)1 << (shift - 1U);
    const int64_t rounded = value >= 0 ? (value + half) >> shift : -((-value + half) >> shift);
    if (rounded > INT16_MAX) {
        if (clipped) ++*clipped;
        return INT16_MAX;
    }
    if (rounded < INT16_MIN) {
        if (clipped) ++*clipped;
        return INT16_MIN;
    }
    return (int16_t)rounded;
}

/* ------------------------------------------------------------------ down2 */

/* 31-tap Hamming low-pass in Q15. Keeping state across packets avoids a
 * periodic edge transient and rejects the upper half-band before decimation. */
static const int16_t s_down2_q15[XIAOTAI_MEDIA_DOWN2_TAPS] = {
    -9, 65, 33, -132, -112, 261, 305, -438,
    -691, 635, 1429, -813, -3041, 937, 10266, 15378,
    10266, 937, -3041, -813, 1429, 635, -691, -438,
    305, 261, -112, -132, 33, 65, -9,
};

void xiaotai_media_down2_reset(xiaotai_media_down2_t *down2)
{
    if (down2) memset(down2, 0, sizeof(*down2));
}

static int16_t down2_push(xiaotai_media_down2_t *down2, int16_t sample, bool emit)
{
    if (!down2->initialized) {
        for (size_t i = 0; i < XIAOTAI_MEDIA_DOWN2_TAPS; ++i) down2->delay[i] = sample;
        down2->initialized = true;
    }
    down2->delay[down2->write_index] = sample;
    size_t index = down2->write_index;
    down2->write_index = (uint8_t)((down2->write_index + 1U) % XIAOTAI_MEDIA_DOWN2_TAPS);
    if (!emit) return 0;
    int64_t accumulator = 0;
    for (size_t tap = 0; tap < XIAOTAI_MEDIA_DOWN2_TAPS; ++tap) {
        accumulator += (int64_t)down2->delay[index] * s_down2_q15[tap];
        index = index == 0U ? XIAOTAI_MEDIA_DOWN2_TAPS - 1U : index - 1U;
    }
    /* Round half up, as the decimator this replaces does (bit-exact). */
    accumulator = (accumulator + (1 << 14)) >> 15;
    if (accumulator > INT16_MAX) return INT16_MAX;
    if (accumulator < INT16_MIN) return INT16_MIN;
    return (int16_t)accumulator;
}

size_t xiaotai_media_down2_process(xiaotai_media_down2_t *down2, const int16_t *input, size_t count,
                                   int16_t *output, size_t capacity)
{
    if (!down2 || !input || !output || (count & 1U) != 0U || capacity < count / 2U) return 0;
    size_t written = 0;
    for (size_t i = 0; i < count; ++i) {
        const int16_t filtered = down2_push(down2, input[i], !down2->emit_phase);
        if (!down2->emit_phase) output[written++] = filtered;
        down2->emit_phase = !down2->emit_phase;
    }
    return written;
}

/* -------------------------------------------------------------------- up2 */

#define FIR_SHIFT 20U

/* Even phase of a 63-tap Blackman-windowed sinc, cutoff at a quarter of the
 * output rate, in Q20; the taps sum to exactly 1 << 20 (unity gain, no
 * equalization). The odd phase of that filter is a single tap of 1: every
 * second output sample is an input sample delayed by 15 inputs. Group delay
 * 31 output samples, independent of block boundaries. */
static const int32_t s_up2_even_q20[XIAOTAI_MEDIA_UP2_HISTORY] = {
    0, 86, -387, 999, -2074, 3824, -6523, 10522,
    -16276, 24411, -35879, 52365, -77387, 120090, -214222, 664739,
    664739, -214222, 120090, -77387, 52365, -35879, 24411, -16276,
    10522, -6523, 3824, -2074, 999, -387, 86, 0,
};
#define UP2_ODD_TAP 15U

void xiaotai_media_up2_reset(xiaotai_media_up2_t *up2, int16_t first)
{
    if (!up2) return;
    for (size_t i = 0; i < XIAOTAI_MEDIA_UP2_HISTORY; ++i) up2->history[i] = first;
    up2->newest = 0;
    up2->initialized = true;
    up2->clipped = 0;
}

static size_t up2_convert(xiaotai_media_up2_t *up2, const int16_t *input, size_t count, int16_t *output)
{
    size_t written = 0;
    for (size_t i = 0; i < count; ++i) {
        up2->newest = (uint8_t)((up2->newest + 1U) % XIAOTAI_MEDIA_UP2_HISTORY);
        up2->history[up2->newest] = input[i];
        int64_t accumulator = 0;
        size_t index = up2->newest; /* age k = 0, 1, ... */
        for (size_t k = 0; k < XIAOTAI_MEDIA_UP2_HISTORY; ++k) {
            accumulator += (int64_t)up2->history[index] * s_up2_even_q20[k];
            index = index == 0U ? XIAOTAI_MEDIA_UP2_HISTORY - 1U : index - 1U;
        }
        /* Reconstruction can overshoot near full scale: saturate at the 16-bit
         * boundary and count it, never wrap and never lower the gain. */
        output[written++] = round_shift(accumulator, FIR_SHIFT, &up2->clipped);
        const size_t odd = (up2->newest + XIAOTAI_MEDIA_UP2_HISTORY - UP2_ODD_TAP) % XIAOTAI_MEDIA_UP2_HISTORY;
        output[written++] = up2->history[odd];
    }
    return written;
}

size_t xiaotai_media_up2_process(xiaotai_media_up2_t *up2, const int16_t *input, size_t count, int16_t *output,
                                 size_t capacity)
{
    if (!up2 || !up2->initialized || !input || !output || count == 0 || count > capacity / 2U) return 0;
    return up2_convert(up2, input, count, output);
}
