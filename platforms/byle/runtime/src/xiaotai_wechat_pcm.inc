#include "../../../common/include/xiaotai_live_playout.h"

/* One 20 ms A-law frame. The caller already owns a 960 sample PCM buffer.
 * Interpolate from the previous endpoint through all 160 source samples.
 * The last point is exact, including when the correction changes sign. */
typedef struct {
    xiaotai_live_clock_t clock;
    int16_t last;
} wechat_playback_t;

static unsigned wechat_decode_16k(wechat_playback_t *state,
                                  const uint8_t *alaw, int16_t *pcm)
{
    _Static_assert(AUDIO_ALAW_FRAME_BYTES == 160 && AUDIO_MAX_FRAME_SAMPLES == 320,
                   "WeChat requires a 20 ms A-law frame");
    unsigned count = xiaotai_live_samples_16k(&state->clock);
    unsigned step = (160U << 15) / count;
    unsigned phase = step, index = 0;
    int32_t right = alaw2linear(alaw[0]);
    int32_t left = state->clock.ramp ? right : state->last;
    for (unsigned i = 0; i < count; ++i) {
        if (phase > 32768U) {
            left = right;
            right = alaw2linear(alaw[++index]);
            phase -= 32768U;
        }
        int32_t v = left + ((right - left) * (int32_t)phase) / 32768;
        if (state->clock.ramp && i < 32U) v = v * (int32_t)(i + 1U) / 32;
        pcm[i] = (int16_t)v;
        phase += step;
    }
    pcm[count - 1U] = state->last = (int16_t)right;
    return count;
}

/* Reuse the last complete raw A-law frame on this playback stack. Find
 * a short similar waveform by matching 2 ms, then fade its predicted
 * continuation to zero. No heap, decoder history or cross-call samples. */
static unsigned wechat_conceal(wechat_playback_t *wx, const uint8_t *alaw, int16_t *pcm)
{
    if (!wx->clock.pending) return 0;
    wx->clock.pending = false;
    unsigned best = 20, cost = UINT32_MAX;
    for (unsigned lag = 20; lag <= 100; ++lag) {
        unsigned err = 0;
        for (unsigned j = 144; j < 160 && err < cost; ++j) {
            int d = (int)alaw2linear(alaw[j]) - (int)alaw2linear(alaw[j-lag]);
            err += (unsigned)(d < 0 ? -d : d);
        }
        if (err < cost) { best = lag; cost = err; }
    }
    int prev = wx->last;
    unsigned k = 160U - best;
    for (unsigned i = 0; i < 80; ++i) {
        int value = alaw2linear(alaw[k++]);
        if (k == 160U) k -= best;
        pcm[2*i] = (int16_t)(((prev + value) / 2) * (159 - (int)i*2) / 160);
        pcm[2*i+1] = (int16_t)(value * (158 - (int)i*2) / 160);
        prev = value;
    }
    return 160U;
}
