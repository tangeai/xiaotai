/* Synthetic mono S16 replay. No microphone, audio device or service required. */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "desktop_aec.h"

enum { MAX_FRAME = 320, FRAMES = 150, WARMUP = 75 };
static int16_t render[FRAMES * MAX_FRAME], near_end[FRAMES * MAX_FRAME];
static int16_t output[FRAMES * MAX_FRAME];

static void generate(int rate)
{
    /* Two independent pitch sweeps with syllable-like amplitude changes.
     * A fixed tone alone could match an unrelated delay. */
    const double tau = 6.283185307179586;
    for (int i = 0; i < FRAMES * (rate / 50); ++i) {
        const double t = (double)i / rate;
        double a = tau * (183 * t + 33 * t * t);
        double b = tau * (499 * t - 21 * t * t);
        render[i] = (int16_t)((0.70 + 0.30 * sin(tau * 3 * t)) *
                             (5400 * sin(a) + 1700 * sin(3 * a)));
        near_end[i] = (int16_t)((0.80 + 0.20 * cos(tau * 4 * t)) *
                               (8400 * sin(b) + 2100 * sin(2 * b)));
    }
}

/* Measure retained speech, not just remaining energy. Allow two frames of
 * algorithmic latency so a delayed near-end signal still scores correctly. */
static double near_gain(int frame)
{
    double best = 0;
    for (int delay = 0; delay <= 2 * frame; ++delay) {
        double cross = 0, power = 0;
        for (int i = WARMUP * frame; i < FRAMES * frame; ++i) {
            const double x = near_end[i - delay];
            cross += output[i] * x;
            power += x * x;
        }
        if (cross / power > best) best = cross / power;
    }
    return best;
}

static double replay(int rate, int delay_ms, bool with_near)
{
    desktop_aec_t *aec = desktop_aec_create(rate);
    assert(aec);
    const int frame = rate / 50;
    const int bytes = frame * (int)sizeof(int16_t);
    /* One frame queued for playback and one available for capture. */
    const int delay = 2 * frame + rate * delay_ms / 1000;
    double input_power = 0, output_power = 0;
    for (int f = 0; f < FRAMES; ++f) {
        const uint64_t now = 1000 + f * 20;
        const int offset = f * frame;
        if (delay_ms)
            desktop_aec_render(aec, render + offset, frame, bytes, now);
        for (int j = 0; j < frame; ++j) {
            const int i = offset + j;
            const int echo = delay_ms && i >= delay ? render[i - delay] / 2 : 0;
            output[i] = (int16_t)(echo + (with_near ? near_end[i] : 0));
            if (f >= WARMUP) input_power += (double)output[i] * output[i];
        }
        desktop_aec_capture(aec, output + offset, bytes, now);
        if (f >= WARMUP)
            for (int j = 0; j < frame; ++j)
                output_power += (double)output[offset + j] * output[offset + j];
    }
    desktop_aec_destroy(aec);
    assert(input_power > 0);
    return with_near ? near_gain(frame) : sqrt(output_power / input_power);
}

int main(void)
{
    for (int rate = 8000; rate <= 16000; rate *= 2) {
        generate(rate);
        const double near_only = replay(rate, 0, true);
        const double short_echo = replay(rate, 37, false);
        const double long_echo = replay(rate, 129, false);
        const double simultaneous = replay(rate, 83, true);
        /* Reopen at the same timestamps without a render reference. */
        const double reopened = replay(rate, 0, true);
        printf("%d Hz: near=%.3f echo37=%.3f echo129=%.3f double_talk=%.3f reopen=%.3f\n",
               rate, near_only, short_echo, long_echo, simultaneous, reopened);
        fflush(stdout);
        assert(near_only > 0.45 && reopened > 0.45);
        assert(fabs(reopened - near_only) < 0.05);
        /* At least 12 dB echo reduction. Compare double talk with the
         * processed near-only reference to isolate extra loss (<8 dB). */
        assert(short_echo < 0.25 && long_echo < 0.25);
        assert(simultaneous > near_only * 0.40);
    }
    return 0;
}
