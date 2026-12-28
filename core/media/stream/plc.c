// SPDX-License-Identifier: MIT
#include "plc.h"

static bool valid_size(unsigned samples)
{
    return samples == XIAOTAI_MEDIA_NET_FRAME || samples == XIAOTAI_MEDIA_BOARD_FRAME;
}

bool xt_plc_init(Plc *p, unsigned samples)
{
    if (!p) return false;
    p->samples = 0;
    if (!valid_size(samples)) return false;
    p->samples = samples;
    p->losses = 0;
    p->tail = 0;
    p->valid = false;
    return true;
}

void xt_plc_frame(Plc *p, const int16_t *pcm, const uint8_t *alaw, int16_t *out)
{
    xt_plc_frame_checked(p, pcm, alaw, p && (pcm || alaw) ? p->samples : 0,
                         out, p ? p->samples : 0);
}

bool xt_plc_frame_checked(Plc *p, const int16_t *pcm, const uint8_t *alaw,
                          size_t samples, int16_t *out, size_t capacity)
{
    if (!p || !out || !valid_size(p->samples) || capacity < p->samples ||
        (pcm && alaw) || samples != (pcm || alaw ? p->samples : 0)) return false;
    enum { FADE_FRAMES = 5 };
    const unsigned count = p->samples;
    const int32_t ramp = (int32_t)count / 4; /* 5 ms at either rate */
    /* Include both endpoints so the next join starts at exact silence. */
    const int32_t span = FADE_FRAMES * (int32_t)count - 1;
    const bool missing = !pcm && !alaw;
    const bool blend = missing || p->losses;
    int32_t gain = span - (int32_t)(p->losses * count);
    for (unsigned i = 0; i < count; ++i) {
        int32_t sample;
        if (missing) {
            sample = p->valid && gain > 0 ? p->history[i] * gain / span : 0;
            --gain;
        } else {
            sample = pcm ? pcm[i] : xiaotai_media_alaw_decode_sample(alaw[i]);
            p->history[i] = (int16_t)sample;
        }
        /* Join the previous tail even when repeating a non-periodic frame.
         * Signed weights keep both extrema inside the 32-bit accumulator. */
        if (blend && (int32_t)i < ramp)
            sample = p->tail + (sample - p->tail) * (int32_t)i / ramp;
        out[i] = (int16_t)sample;
    }
    p->tail = out[count - 1];
    if (!missing) {
        p->valid = true;
        p->losses = 0;
    } else if (p->losses < FADE_FRAMES) {
        ++p->losses;
    }
    return true;
}
