/* Noise suppression placeholder for Byle.
 *
 * The Beken NS library is not available. The product only uses the speech
 * flag for diagnostics; keep the interface and a simple energy decision until
 * the Byle ANS library is wired into the capture path. */
#include "xiaotai_audio_ns.h"

#include <stdlib.h>

static uint32_t sample_abs(int16_t sample)
{
    return sample == INT16_MIN ? 32768U :
           (uint32_t)(sample < 0 ? -sample : sample);
}

bool xiaotai_audio_ns_start(xiaotai_audio_ns_t *ns,
                            uint32_t sample_rate_hz,
                            size_t frame_samples,
                            int suppression_db)
{
    if (ns == NULL || frame_samples == 0U) return false;
    ns->sample_rate_hz = sample_rate_hz;
    ns->frame_samples = frame_samples;
    ns->suppression_db = suppression_db;
    ns->initialized = true;
    return true;
}

bool xiaotai_audio_ns_process(xiaotai_audio_ns_t *ns,
                              int16_t *samples,
                              size_t sample_count,
                              bool *speech)
{
    if (ns == NULL || !ns->initialized || samples == NULL || speech == NULL) {
        return false;
    }
    uint32_t peak = 0;
    for (size_t i = 0; i < sample_count; ++i) {
        uint32_t value = sample_abs(samples[i]);
        if (value > peak) peak = value;
    }
    *speech = peak >= 512U;
    return true;
}

bool xiaotai_audio_ns_ready(const xiaotai_audio_ns_t *ns)
{
    return ns != NULL && ns->initialized;
}

void xiaotai_audio_ns_stop(xiaotai_audio_ns_t *ns)
{
    if (ns != NULL) ns->initialized = false;
}
