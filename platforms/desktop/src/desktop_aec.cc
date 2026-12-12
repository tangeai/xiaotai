#include "desktop_aec.h"
#include <modules/audio_processing/include/audio_processing.h>
#include <cstdlib>
#include <cstring>
#include <new>

// One state per session, owned by the network thread. Keep the render
// reference on the SDL playback timeline rather than using packet arrival.
enum { MAX_FRAME = 320, HISTORY = 32768 };
struct desktop_aec {
    rtc::scoped_refptr<webrtc::AudioProcessing> apm;
    int frame, per_ms;
    int64_t render_end, capture_end;
    int16_t reference[HISTORY];
};

void desktop_aec_destroy(desktop_aec_t *a) { delete a; }

desktop_aec_t *desktop_aec_create(int rate)
{
    if (rate != 8000 && rate != 16000) return nullptr;
    auto *a = new (std::nothrow) desktop_aec{};
    if (!a) return nullptr;
    a->frame = rate / 50;
    a->per_ms = rate / 1000;
    a->apm = webrtc::AudioProcessingBuilder().Create();
    if (!a->apm) {
        delete a;
        return nullptr;
    }
    webrtc::AudioProcessing::Config config;
    config.echo_canceller.enabled = true;
    config.echo_canceller.mobile_mode = false; // WebRTC AEC3
    config.high_pass_filter.enabled = true;
    a->apm->ApplyConfig(config);
    return a;
}

void desktop_aec_render(desktop_aec_t *a, const int16_t *pcm, int count, int queued_bytes, uint64_t now)
{
    if (!a || count <= 0) return;
    int64_t start = (int64_t)now * a->per_ms + queued_bytes / 2;
    /* Ignore jitter from the SDL backend consuming audio in chunks. */
    if (a->render_end && llabs(start - a->render_end) <= a->frame) start = a->render_end;
    if (start > a->render_end) {
        int64_t gap = start - a->render_end;
        if (gap >= HISTORY) memset(a->reference, 0, sizeof(a->reference));
        else for (int64_t i = a->render_end; i < start; ++i) a->reference[i % HISTORY] = 0;
    }
    for (int i = 0; i < count; ++i) a->reference[(start + i) % HISTORY] = pcm[i];
    a->render_end = start + count;
}

/* Look for delayed loudspeaker copies before applying suppression. The
 * playback and USB capture clocks are independent on macOS. */
static bool echo_dominates(desktop_aec_t *a, int64_t start, const int16_t *mic)
{
    if (!a->render_end || start > a->render_end + 300 * a->per_ms) return false;
    double power = 0;
    for (int i = 0; i < a->frame; ++i) power += (double)mic[i] * mic[i];
    if (power < 400 * a->frame) return false;
    for (int lag = 0; lag <= 250 * a->per_ms; lag += 2) {
        int64_t t = start - lag;
        if (t < 0 || t + a->frame > a->render_end || t < a->render_end - HISTORY) continue;
        double dot = 0, energy = 0;
        for (int i = 0; i < a->frame; ++i) {
            int x = a->reference[(t + i) % HISTORY];
            energy += (double)x * x;
            dot += (double)x * mic[i];
        }
        if (energy < 400 * a->frame) continue;
        // Require a strong match after AEC3. This covers narrow-band
        // sounds before the adaptive delay estimator has converged.
        if (dot * dot > 0.25 * energy * power) return true;
    }
    return false;
}

void desktop_aec_capture(desktop_aec_t *a, int16_t *pcm, int available_bytes, uint64_t now)
{
    if (!a) return;
    int64_t start = (int64_t)now * a->per_ms - available_bytes / 2;
    if (a->capture_end && llabs(start - a->capture_end) <= a->frame) start = a->capture_end;
    a->capture_end = start + a->frame;
    int16_t far[MAX_FRAME] = {0}, clean[MAX_FRAME];
    for (int i = 0; i < a->frame; ++i) {
        int64_t t = start + i;
        if (t >= 0 && t < a->render_end && t >= a->render_end - HISTORY)
            far[i] = a->reference[t % HISTORY];
    }
    // APM accepts 10 ms per call. Split the 20 ms A-law transport frame.
    const webrtc::StreamConfig mono(a->per_ms * 1000, 1);
    const int block = a->frame / 2;
    for (int offset = 0; offset < a->frame; offset += block) {
        if (a->apm->ProcessReverseStream(far + offset, mono, mono, far + offset) != 0 ||
            a->apm->set_stream_delay_ms(0) != 0 ||
            a->apm->ProcessStream(pcm + offset, mono, mono, clean + offset) != 0) {
            memset(clean + offset, 0, block * sizeof(*pcm));
        }
    }
    if (echo_dominates(a, start, clean)) {
        for (int i = 0; i < a->frame; ++i) clean[i] /= 64;
    }
    memcpy(pcm, clean, a->frame * sizeof(*pcm));
}
