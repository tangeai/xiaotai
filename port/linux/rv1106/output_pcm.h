// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* Ultra W routes TX left to the speaker and TX right to the VQE loopback.
 * At low speaker levels the squared volume curve also starves the echo
 * canceller. Give only the reference 24 dB of headroom relative to the
 * speaker, capped at unity. Scale from the original PCM to avoid amplifying
 * quantization error or clipping peaks. Mute still silences both channels. */
static inline void xt_output_stereo(int16_t *dst, const int16_t *src,
                                    unsigned count, int percent)
{
    const int32_t gain = percent >= 0 && percent <= 100 ? percent * percent : 0;
    const int32_t ref_gain = gain * 16 < 10000 ? gain * 16 : 10000;
    for (unsigned i = 0; i < count; ++i) {
        const int32_t sample = src[i];
        dst[2*i] = (int16_t)(sample * gain / 10000);
        dst[2*i+1] = (int16_t)(sample * ref_gain / 10000);
    }
}
