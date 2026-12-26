// SPDX-License-Identifier: MIT
#pragma once
#include "record_ogg.h"

/* Meter only. Subtract the ADC offset and use mean absolute deviation
 * so a single spike cannot light up an entire column. Never alter PCM. */
static inline unsigned xt_wave_energy(const int16_t *pcm)
{
    int sum=0;
    for (unsigned i=0; i<REC_FRAME; ++i) sum+=pcm[i];
    int center=sum/(int)REC_FRAME;
    unsigned total=0;
    for (unsigned i=0; i<REC_FRAME; ++i) {
        int d=pcm[i]-center;
        total+=(unsigned)(d<0 ? -d : d);
    }
    return total/REC_FRAME;
}

static inline uint8_t xt_wave_level(unsigned energy)
{
    /* Leave low-level room noise on the baseline. Keep headroom for
     * louder syllables without applying a gate to the recording. */
    if (energy<=160U) return 0;
    energy-=160U;
    return (uint8_t)(100U*energy/(energy+1150U));
}
