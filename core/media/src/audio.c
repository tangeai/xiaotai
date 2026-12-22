// SPDX-License-Identifier: MIT
#include "pipeline.h"
#include "xiaotai/framework.h"
#include <string.h>

/* Device 0 is immutable for the boot. Only the serialized controller
 * opens devices. A failed rollback in one direction never poisons the other. */
static bool input_terminal, output_terminal;

#if MEDIA_HAS_DEVICES
#include "xiaotai/hal_audio_aec.h"

/* Keep the original read cadence and publish at most one packet per read.
 * A filter block can straddle reads in either direction. */
typedef struct media_aec {
    xiaotai_hal_audio_aec_t *handle;
    size_t block, filled, ready;
    bool primed, failed;
    int16_t samples[];
} media_aec_t;

static const xiaotai_hal_audio_aec_config_t format = {XIAOTAI_MEDIA_BOARD_RATE, 16};

static xiaotai_media_status_t prepare_filter(media_session_t *s)
{
    if (s->reference == s->mic->desc.channels) return XIAOTAI_MEDIA_OK;
    xiaotai_hal_audio_aec_caps_t caps;
    xiaotai_err_t err = xiaotai_hal_audio_aec_query(&format, &caps);
    /* A reference slot does not guarantee a filter backend on this build. */
    if (err == XIAOTAI_ERR_NOT_SUPPORTED) return XIAOTAI_MEDIA_OK;
    if (err) return media_error(err);
    /* Limit buffering to 64 ms of filter input. Two input planes plus
     * the clean queue (less than block + frame before each read). */
    size_t n = caps.frame_samples;
    if (caps.rate_hz != format.rate_hz || caps.reference_channels != 1 || !n || n > 1024)
        return XIAOTAI_MEDIA_UNSUPPORTED;
    size_t bytes = sizeof(media_aec_t) + (3 * n + 2 * XIAOTAI_MEDIA_BOARD_FRAME) * sizeof(int16_t);
    media_aec_t *a = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, bytes);
    if (!a) return XIAOTAI_MEDIA_NO_MEMORY;
    *a = (media_aec_t){.block = n};
    s->aec = a;
    return XIAOTAI_MEDIA_OK;
}

static bool close_filter(media_session_t *s)
{
    if (!s->aec || !s->aec->handle) return true;
    xiaotai_err_t err = xiaotai_hal_audio_aec_close(s->aec->handle);
    s->aec->handle = NULL;
    return !err;
}
#endif

static bool capture_pcm(media_session_t *s, unsigned epoch)
{
    const size_t frame = XIAOTAI_MEDIA_BOARD_FRAME;
    const unsigned channels = s->mic->desc.channels;
#if MEDIA_HAS_DEVICES
    media_aec_t *a = s->aec;
    if (a) {
        int16_t *mic = a->samples, *ref = mic + a->block, *clean = ref + a->block;
        size_t pending = (a->ready + a->filled) / frame;
        for (size_t i = 0; i < frame && !a->failed; ++i) {
            mic[a->filled] = s->input[i * channels + s->slot];
            ref[a->filled] = s->input[i * channels + s->reference];
            if (++a->filled != a->block) continue;
            if (xiaotai_hal_audio_aec_process(a->handle, mic, ref, clean + a->ready, a->block)) {
                /* History is undefined. Resume only with a fresh handle. */
                a->failed = true;
                media_fault(s);
                break;
            }
            a->ready += a->block;
            a->filled = 0;
        }
        if (a->failed) {
            media_lock();
            if (s->phase == RUNNING && epoch == s->epoch) {
                media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_AUDIO];
                media_add(&s->diag.audio_drops, pending + 1 + lane->ready);
                lane->ready = false;
            }
            media_unlock();
            a->ready = a->filled = 0;
            return false;
        }
        /* At most block - 1 samples are incomplete. Once primed, every
         * subsequent read guarantees another full output frame. */
        if (!a->primed && frame % a->block && a->ready + a->filled < frame + a->block - 1) return false;
        a->primed = true;
        memcpy(s->input, clean, frame * sizeof *clean);
        a->ready -= frame;
        memmove(clean, clean + frame, a->ready * sizeof *clean);
        return true;
    }
#else
    (void)epoch;
#endif
    for (size_t i = 0; i < frame; ++i) s->input[i] = s->input[i * channels + s->slot];
    return true;
}

static bool pcm(const xiaotai_audio_desc_t *d)
{
    return d->encoding == XIAOTAI_AUDIO_PCM16 && d->rate_hz == XIAOTAI_MEDIA_BOARD_RATE && d->channels &&
           d->channels <= XIAOTAI_AUDIO_CHANNELS_MAX;
}

xiaotai_media_status_t media_audio_prepare(media_session_t *s)
{
    if ((s->cfg.capture && input_terminal) || (s->cfg.playback && output_terminal)) return XIAOTAI_MEDIA_IO;
    if (s->cfg.capture) {
        const xiaotai_audio_input_t *m = s->mic = MEDIA_HAS_DEVICES ? xiaotai_hal_audio_input(0) : NULL;
        /* An unbounded read cannot be joined safely on stop. */
        if (!m || !pcm(&m->desc) || !m->open || !m->read || !m->close || !m->info.read_timeout_ms)
            return XIAOTAI_MEDIA_UNSUPPORTED;
        while (s->slot < m->desc.channels && m->desc.roles[s->slot] != XIAOTAI_CHANNEL_MIC) ++s->slot;
        while (s->reference < m->desc.channels && m->desc.roles[s->reference] != XIAOTAI_CHANNEL_REFERENCE)
            ++s->reference;
        if (m->desc.frame_ms || s->slot == m->desc.channels) return XIAOTAI_MEDIA_UNSUPPORTED;
#if MEDIA_HAS_DEVICES
        xiaotai_media_status_t status = prepare_filter(s);
        if (status) return status;
#endif
        s->input =
            xiaotai_mem_alloc(XIAOTAI_MEM_BULK, XIAOTAI_MEDIA_BOARD_FRAME * m->desc.channels * sizeof(int16_t));
        if (!s->input) return XIAOTAI_MEDIA_NO_MEMORY;
    }
    if (s->cfg.playback) {
        const xiaotai_audio_output_t *p = s->speaker = MEDIA_HAS_DEVICES ? xiaotai_hal_audio_output(0) : NULL;
        if (!p || !pcm(&p->desc) || !p->open || !p->close || !p->write || !p->set_volume)
            return XIAOTAI_MEDIA_UNSUPPORTED;
        s->output =
            xiaotai_mem_alloc(XIAOTAI_MEM_BULK, XIAOTAI_MEDIA_BOARD_FRAME * p->desc.channels * sizeof(int16_t));
        if (!s->output) return XIAOTAI_MEDIA_NO_MEMORY;
    }
    if (s->cfg.decode_audio) {
        s->capacity = s->policy == XIAOTAI_PLAYBACK_BURST        ? XIAOTAI_PCMA_RATE_HZ * 20
                      : s->policy == XIAOTAI_PLAYBACK_CONTINUOUS ? PRIME_BYTES + XIAOTAI_PCMA_DOWN_MAX
                                                                 : PLAY_DEPTH * XIAOTAI_PCMA_DOWN_MAX;
        s->queue = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, s->capacity * sizeof *s->queue);
        if (!s->queue) return XIAOTAI_MEDIA_NO_MEMORY;
    }
    return XIAOTAI_MEDIA_OK;
}

static void report_level(media_session_t *s, const int16_t *pcm, size_t n, bool input)
{
    uint32_t peak = 0;
    for (size_t i = 0; i < n; ++i) {
        uint32_t magnitude = pcm[i] < 0 ? -(int32_t)pcm[i] : pcm[i];
        if (magnitude > peak) peak = magnitude;
    }
    const uint64_t data[] = {s->generation, peak};
    (void)xiaotai_event_emit(input ? "media.input_level" : "media.output_level", NULL, data, sizeof data);
}

/* PCM16 squares need up to 94 bits over a saturated sample count. Compare
 * candidate^2 * count as three limbs so even a long run rounds down exactly. */
static void measure(media_energy_t *energy, uint64_t *count, uint16_t *rms, const int16_t *pcm, size_t n)
{
    if (n > UINT64_MAX - *count) n = UINT64_MAX - *count;
    if (!n) return;
    uint64_t sum = 0;
    for (size_t i = 0; i < n; i++)
        sum += (int32_t)pcm[i] * pcm[i];
    *count += n;
    energy->low += sum;
    energy->high += energy->low < sum;
    uint32_t root = 0;
    for (uint32_t bit = 32768; bit; bit >>= 1) {
        uint64_t candidate = root + bit;
        uint64_t square = candidate * candidate;
        uint64_t lower = square * (uint32_t)*count;
        uint64_t upper = square * (*count >> 32) + (lower >> 32);
        uint64_t low = (upper << 32) | (uint32_t)lower;
        if ((upper >> 32) < energy->high || ((upper >> 32) == energy->high && low <= energy->low)) root += bit;
    }
    *rms = (uint16_t)root;
}

static uint32_t overruns(const xiaotai_audio_input_t *m)
{
    xiaotai_audio_stats_t stats = {0};
    if (m->stats) m->stats(m->self, &stats);
    return stats.overruns;
}

static void capture(void *arg)
{
    media_session_t *s = arg;
    const xiaotai_audio_input_t *m = s->mic;
    const size_t bytes = XIAOTAI_MEDIA_BOARD_FRAME * m->desc.channels * sizeof(int16_t);
    unsigned settle = 0;
    uint32_t last = 0;
    xiaotai_media_bridge_t bridge = {0};
    media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_AUDIO];
    media_lock();
    while (s->phase == STARTING || s->launching) media_pause_locked();
    while (s->phase == RUNNING && !s->park_input) {
        unsigned epoch = s->epoch;
        bool transmit = s->cfg.transmit;
        media_unlock();
        if (transmit && !bridge.open) {
            settle = (m->info.settle_ms + 19U) / 20U;
            xiaotai_media_bridge_open(&bridge);
            if (!settle) last = overruns(m);
        }
        size_t got = 0;
        xiaotai_err_t err = m->read(m->self, s->input, bytes, &got);
        bool bad = err || got != bytes;
        bool settling = settle != 0;
        uint32_t delta = 0;
        if (transmit) {
            if (settle) {
                if (!bad) {
                    --settle;
                    if (!settle) last = overruns(m);
                }
            } else {
                /* Admit the sample before the gate closes. Reads that finish
                 * after closure cannot charge the closed interval. */
                media_lock();
                bool sample = epoch == s->epoch;
                s->sampling_overruns = sample;
                media_unlock();
                if (sample) {
                    uint32_t now = overruns(m);
                    delta = now - last;
                    last = now;
                }
            }
        }
        media_lock();
        if (bad) media_add(&s->diag.audio_read_errors, 1);
        media_add(&s->diag.capture_overruns, delta);
        s->sampling_overruns = false;
        bool admit = transmit && !settling && epoch == s->epoch && s->phase == RUNNING;
        media_unlock();
        if (bad) {
            if (err != XIAOTAI_ERR_TIMEOUT) media_fault(s);
            xiaotai_delay_ms(1);
        } else if (admit && capture_pcm(s, epoch)) {
            uint8_t data[XIAOTAI_PCMA_UP_BYTES];
            size_t n = 0;
            xiaotai_media_bridge_uplink(&bridge, s->input, XIAOTAI_MEDIA_BOARD_FRAME, data, sizeof data, &n);
            uint32_t stamp = (uint32_t)(xiaotai_time_us() / 1000);
            media_lock();
            bool current = s->phase == RUNNING && epoch == s->epoch;
            if (current) {
                measure(&s->input_energy, &s->diag.input_samples, &s->diag.input_rms, s->input,
                        XIAOTAI_MEDIA_BOARD_FRAME);
                if (lane->ready || lane->busy) media_add(&s->diag.audio_drops, 1);
            }
            bool publish = current && !lane->busy;
            if (publish) {
                memcpy(s->encoded, data, n);
                lane->frame = (xiaotai_media_frame_t){XIAOTAI_FRAME_PCMA, s->encoded, n, stamp, false};
                lane->ready = true;
            }
            media_unlock();
            if (publish) report_level(s, s->input, XIAOTAI_MEDIA_BOARD_FRAME, true);
        }
        media_lock();
    }
    xiaotai_media_bridge_close(&bridge);
    s->capturing = false;
    media_unlock();
    media_finished(s);
}

static xiaotai_err_t apply(media_session_t *s)
{
    const xiaotai_audio_output_t *p = s->speaker;
    media_lock();
    if (!s->output_dirty) {
        media_unlock();
        return XIAOTAI_OK;
    }
    s->output_dirty = false;
    bool muted = s->muted;
    unsigned percent = muted ? 0 : s->volume;
    media_unlock();
    xiaotai_err_t err = p->set_volume(p->self, percent);
    if (!err && p->set_muted) err = p->set_muted(p->self, muted);
    if (err) {
        media_lock();
        s->output_dirty = true;
        media_unlock();
    }
    return err;
}

/* The playback worker owns the current decoded block. Never replay a failed
 * write. Check the stop deadline between device calls, including flush. */
static bool expired(media_session_t *s)
{
    media_lock();
    while (s->phase == STOPPING && !s->deadline) media_pause_locked();
    bool drop = s->deadline && xiaotai_time_us() >= s->deadline;
    if (drop && s->deadline > 0) s->timeout = true;
    media_unlock();
    return drop;
}

static void write_samples(media_session_t *s, const int16_t *samples, size_t n)
{
    const xiaotai_audio_output_t *p = s->speaker;
    size_t limit = p->info.max_write_frames;
    if (!limit || limit > XIAOTAI_MEDIA_BOARD_FRAME) limit = XIAOTAI_MEDIA_BOARD_FRAME;
    while (n && !expired(s)) {
        size_t block = n < limit ? n : limit;
        for (size_t i = 0; i < block * p->desc.channels; ++i)
            s->output[i] = samples ? samples[i / p->desc.channels] : 0;
        bool setup_failed = apply(s) != XIAOTAI_OK;
        if (expired(s)) return;
        if (setup_failed || p->write(p->self, s->output, block * p->desc.channels * sizeof(int16_t))) {
            media_lock();
            if (!setup_failed) media_add(&s->diag.playback_write_errors, 1);
            if (samples) media_add(&s->diag.audio_drops, 1);
            media_unlock();
            media_fault(s);
            if (!samples) xiaotai_delay_ms(1);
            return;
        }
        if (!(p->info.flags & XIAOTAI_AUDIO_OUTPUT_PACED)) {
            int64_t until = xiaotai_time_us() + (int64_t)block * 1000000 / XIAOTAI_MEDIA_BOARD_RATE;
            while (xiaotai_time_us() < until) {
                if (expired(s)) return;
                xiaotai_delay_ms(1);
            }
        }
        if (samples) samples += block;
        n -= block;
    }
}

static void playback(void *arg)
{
    media_session_t *s = arg;
    xiaotai_media_bridge_t bridge = {0};
    xiaotai_media_bridge_open(&bridge);
    media_lock();
    while (s->phase == STARTING) media_pause_locked();
    bool continuous = s->policy == XIAOTAI_PLAYBACK_CONTINUOUS;
    bool primed = false;
    while (s->phase == RUNNING || s->count) {
        if (continuous && !primed && s->count)
            primed = s->queued >= PRIME_BYTES || xiaotai_time_us() >= s->prime_deadline;
        /* Draining bypasses priming. An empty primed queue emits silence only while running. */
        if (s->park_output || (s->phase == RUNNING && (continuous ? !primed : !s->count))) {
            media_pause_locked();
            continue;
        }
        audio_packet_t packet;
        packet.size = 0;
        if (s->count) {
            uint16_t sample;
            do {
                sample = s->queue[s->head];
                packet.data[packet.size++] = (uint8_t)sample;
                if (++s->head == s->capacity) s->head = 0;
            } while (!(sample & PACKET_END));
            s->queued -= packet.size;
            --s->count;
        }
        s->writing = true;
        media_unlock();
        if (expired(s)) {
            media_lock();
            s->writing = false;
            break;
        }
        if (!packet.size) {
            if (s->enabled)
                write_samples(s, NULL, XIAOTAI_MEDIA_BOARD_FRAME);
            else
                xiaotai_delay_ms(1);
            media_lock();
            s->writing = false;
            continue;
        }
        int16_t pcm[2 * XIAOTAI_PCMA_DOWN_MAX];
        size_t n = 0;
        xiaotai_media_bridge_downlink(&bridge, packet.data, packet.size, pcm, 2 * XIAOTAI_PCMA_DOWN_MAX, &n);
        media_lock();
        measure(&s->decoded_energy, &s->diag.decoded_samples, &s->diag.decoded_rms, pcm, n);
        if (s->speaker && !s->enabled) media_add(&s->diag.audio_drops, 1);
        media_unlock();
        report_level(s, pcm, n, false);
        if (s->speaker && s->speaker_open && s->enabled) write_samples(s, pcm, n);
        media_lock();
        s->writing = false;
    }
    media_unlock();
    if (bridge.stats.frames_down && s->enabled && s->speaker->flush_frames)
        write_samples(s, NULL, s->speaker->flush_frames(s->speaker->self));
    xiaotai_media_bridge_close(&bridge);
    media_finished(s);
}

static xiaotai_media_status_t open_input(media_session_t *s)
{
    if (input_terminal) return XIAOTAI_MEDIA_IO;
#if MEDIA_HAS_DEVICES
    if (s->aec) {
        *s->aec = (media_aec_t){.block = s->aec->block};
        xiaotai_err_t err = xiaotai_hal_audio_aec_open(&format, &s->aec->handle);
        if (err) return media_error(err);
    }
#endif
    xiaotai_err_t err = s->mic->open(s->mic->self);
    if (err == XIAOTAI_ERR_INVALID_STATE) input_terminal = true;
    s->mic_open = !err;
    return media_error(err);
}

static xiaotai_media_status_t open_output(media_session_t *s)
{
    if (output_terminal) return XIAOTAI_MEDIA_IO;
    const xiaotai_audio_output_t *p = s->speaker;
    xiaotai_err_t err = p->open(p->self);
    if (err == XIAOTAI_ERR_INVALID_STATE) output_terminal = true;
    if (err) return media_error(err);
    s->speaker_open = true;
    s->output_dirty = true;
    if ((err = apply(s))) return media_error(err);
    if (p->set_enabled && (err = p->set_enabled(p->self, true))) return media_error(err);
    s->enabled = true;
    return XIAOTAI_MEDIA_OK;
}

static bool close_output(media_session_t *s)
{
    const xiaotai_audio_output_t *p = s->speaker;
    bool failed = s->enabled && p->set_enabled && p->set_enabled(p->self, false);
    s->enabled = false;
    if (s->speaker_open && p->close(p->self)) return false;
    s->speaker_open = false;
    return !failed;
}

static xiaotai_media_status_t start_reader(media_session_t *s)
{
    s->capturing = true;
    xiaotai_media_status_t status = media_spawn(s, "media_input", capture);
    if (status) s->capturing = false;
    return status;
}

/* The epoch alone cannot date samples queued below read(). Park the reader,
 * then use the HAL close/drop guarantee. A shared clock keeps capture alive
 * until the last part closes, so park and cycle that output as well. */
xiaotai_media_status_t media_refresh_capture_locked(media_session_t *s)
{
    bool shared = s->speaker && s->mic->info.group && s->mic->info.group == s->speaker->info.group;
    if (input_terminal || (shared && output_terminal)) return XIAOTAI_MEDIA_IO;
    s->park_input = true;
    s->park_output = shared;
    while (s->capturing || (shared && s->writing)) media_pause_locked();
    media_unlock();
    xiaotai_media_status_t result = XIAOTAI_MEDIA_OK;
#if MEDIA_HAS_DEVICES
    if (!close_filter(s)) result = XIAOTAI_MEDIA_IO;
#endif
    if (shared && !close_output(s)) result = XIAOTAI_MEDIA_IO;
    if (s->mic_open) {
        if (s->mic->close(s->mic->self)) result = XIAOTAI_MEDIA_IO;
        else s->mic_open = false;
    }
    bool reopening = !result;
    if (reopening) result = open_input(s);
    if (shared && !s->speaker_open) {
        xiaotai_media_status_t output = open_output(s);
        if (output) {
            close_output(s);
            media_fault(s);
            result = output;
        }
    }
    /* Hold the replacement reader until the controller commits the epoch.
     * The old reader has already released all access to its filter. */
    s->launching = true;
    if (!result) result = start_reader(s);
    if (result && reopening) {
#if MEDIA_HAS_DEVICES
        if (!close_filter(s)) result = XIAOTAI_MEDIA_IO;
#endif
        if (s->mic_open && s->mic->close(s->mic->self)) result = XIAOTAI_MEDIA_IO;
        else s->mic_open = false;
    }
    media_lock();
    s->launching = false;
    s->park_input = s->park_output = false;
    return result;
}

xiaotai_media_status_t media_audio_start(media_session_t *s)
{
    if ((s->mic && input_terminal) || (s->speaker && output_terminal)) return XIAOTAI_MEDIA_IO;
    xiaotai_media_status_t opened = s->mic ? open_input(s) : XIAOTAI_MEDIA_OK;
    if (!opened && s->speaker) opened = open_output(s);
    if (opened) return opened;
    xiaotai_media_status_t result = s->mic ? start_reader(s) : XIAOTAI_MEDIA_OK;
    if (!result && s->cfg.decode_audio) result = media_spawn(s, "media_output", playback);
    return result;
}

void media_audio_close(media_session_t *s)
{
#if MEDIA_HAS_DEVICES
    if (!close_filter(s)) s->io = true;
#endif
    if (!close_output(s)) s->io = true;
    if (s->mic_open && s->mic->close(s->mic->self)) s->io = true;
    s->mic_open = false;
}
