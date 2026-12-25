// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* Ultra W routes TX left to the speaker and TX right to the hardware
 * echo reference. Use one level per DMA buffer on both channels, even
 * on images whose AO volume register has no effect on the PCM path.
 * The squared amplitude curve uses a fixed scale. It never estimates
 * levels from speech or changes the microphone/capture buffer. */
static inline void xt_output_stereo(int16_t *dst, const int16_t *src,
                                    unsigned count, int percent)
{
    const int32_t gain = percent >= 0 && percent <= 100 ? percent * percent : 0;
    for (unsigned i = 0; i < count; ++i) {
        const int16_t sample = (int16_t)((int32_t)src[i] * gain / 10000);
        dst[2*i] = sample;
        dst[2*i+1] = sample;
    }
}
