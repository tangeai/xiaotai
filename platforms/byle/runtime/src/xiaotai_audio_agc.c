/* Automatic gain control placeholder for Byle.
 *
 * The Beken AGC library is not available. Keep the interface and report the
 * peaks; the Byle audio path applies digital volume on playback. */
#include "xiaotai_audio_agc.h"

#include <stdlib.h>

static uint32_t sample_abs(int16_t sample)
{
    return sample == INT16_MIN ? 32768U :
           (uint32_t)(sample < 0 ? -sample : sample);
}

bool xiaotai_audio_agc_start(xiaotai_audio_agc_t *agc,
                             uint32_t sample_rate_hz,
                             size_t frame_samples)
{
    if (agc == NULL || frame_samples == 0U) return false;
    agc->instance = (void *)1; /* marks ready; no allocation */
    agc->sample_rate_hz = sample_rate_hz;
    agc->frame_samples = frame_samples;
    return true;
}

bool xiaotai_audio_agc_process(xiaotai_audio_agc_t *agc,
                               int16_t *samples,
                               size_t sample_count,
                               xiaotai_audio_agc_stats_t *stats)
{
    if (agc == NULL || agc->instance == NULL || samples == NULL) return false;
    uint32_t peak = 0;
    for (size_t i = 0; i < sample_count; ++i) {
        uint32_t value = sample_abs(samples[i]);
        if (value > peak) peak = value;
    }
    if (stats != NULL) {
        stats->input_peak = peak;
        stats->output_peak = peak;
        stats->limited_samples = 0;
    }
    return true;
}

bool xiaotai_audio_agc_ready(const xiaotai_audio_agc_t *agc)
{
    return agc != NULL && agc->instance != NULL;
}

void xiaotai_audio_agc_stop(xiaotai_audio_agc_t *agc)
{
    if (agc != NULL) agc->instance = NULL;
}
