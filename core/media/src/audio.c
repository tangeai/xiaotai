// SPDX-License-Identifier: MIT
#include "pipeline.h"
#include "xiaotai/framework.h"
#include <string.h>

static bool pcm(const xiaotai_audio_desc_t *d)
{
    return d->encoding == XIAOTAI_AUDIO_PCM16 && d->rate_hz == XIAOTAI_MEDIA_BOARD_RATE && d->channels &&
           d->channels <= XIAOTAI_AUDIO_CHANNELS_MAX;
}

xiaotai_media_status_t media_audio_prepare(media_session_t *s)
{
    if (s->cfg.capture) {
        const xiaotai_audio_input_t *m = s->mic = xiaotai_hal_audio_input(0);
        /* An unbounded read cannot be joined safely on stop. */
        if (!m || !pcm(&m->desc) || !m->open || !m->read || !m->close || !m->info.read_timeout_ms)
            return XIAOTAI_MEDIA_UNSUPPORTED;
        while (s->slot < m->desc.channels && m->desc.roles[s->slot] != XIAOTAI_CHANNEL_MIC) ++s->slot;
        if (s->slot == m->desc.channels) return XIAOTAI_MEDIA_UNSUPPORTED;
        s->input =
            xiaotai_mem_alloc(XIAOTAI_MEM_BULK, XIAOTAI_MEDIA_BOARD_FRAME * m->desc.channels * sizeof(int16_t));
        if (!s->input) return XIAOTAI_MEDIA_NO_MEMORY;
    }
    if (s->cfg.playback) {
        const xiaotai_audio_output_t *p = s->speaker = xiaotai_hal_audio_output(0);
        if (!p || !pcm(&p->desc) || !p->open || !p->close || !p->write || !p->set_volume)
            return XIAOTAI_MEDIA_UNSUPPORTED;
        s->output =
            xiaotai_mem_alloc(XIAOTAI_MEM_BULK, XIAOTAI_MEDIA_BOARD_FRAME * p->desc.channels * sizeof(int16_t));
        if (!s->output) return XIAOTAI_MEDIA_NO_MEMORY;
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

static void capture(void *arg)
{
    media_session_t *s = arg;
    const xiaotai_audio_input_t *m = s->mic;
    const size_t bytes = XIAOTAI_MEDIA_BOARD_FRAME * m->desc.channels * sizeof(int16_t);
    unsigned settle = (m->info.settle_ms + 19U) / 20U;
    xiaotai_media_bridge_t bridge = {0};
    media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_AUDIO];
    unsigned previous = 0;
    media_lock();
    while (s->phase == STARTING) media_pause_locked();
    while (s->phase == RUNNING) {
        unsigned epoch = s->epoch;
        bool transmit = s->cfg.transmit;
        media_unlock();
        size_t got = 0;
        xiaotai_err_t err = m->read(m->self, s->input, bytes, &got);
        if (err || got != bytes) {
            if (err != XIAOTAI_ERR_TIMEOUT) media_fault(s);
            xiaotai_delay_ms(1);
        } else if (settle)
            --settle;
        else if (transmit) {
            if (!bridge.open || previous != epoch) {
                xiaotai_media_bridge_close(&bridge);
                xiaotai_media_bridge_open(&bridge);
                previous = epoch;
            }
            for (size_t i = 0; i < XIAOTAI_MEDIA_BOARD_FRAME; i++)
                s->input[i] = s->input[i * m->desc.channels + s->slot];
            uint8_t data[XIAOTAI_PCMA_UP_BYTES];
            size_t n = 0;
            xiaotai_media_bridge_uplink(&bridge, s->input, XIAOTAI_MEDIA_BOARD_FRAME, data, sizeof data, &n);
            uint32_t stamp = (uint32_t)(xiaotai_time_us() / 1000);
            media_lock();
            bool publish = s->phase == RUNNING && epoch == s->epoch && !lane->busy;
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
    media_unlock();
    xiaotai_media_bridge_close(&bridge);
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
        if (apply(s)) {
            media_fault(s);
            return;
        }
        if (expired(s)) return;
        if (p->write(p->self, s->output, block * p->desc.channels * sizeof(int16_t))) {
            media_fault(s);
            return;
        }
        if (!(p->info.flags & XIAOTAI_AUDIO_OUTPUT_PACED)) xiaotai_delay_ms((block + 15) / 16);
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
    while (s->phase == RUNNING || s->count) {
        if (!s->count) {
            media_pause_locked();
            continue;
        }
        audio_packet_t packet = s->queue[s->head];
        s->head = (s->head + 1) % PLAY_DEPTH;
        --s->count;
        media_unlock();
        if (expired(s)) {
            media_lock();
            break;
        }
        int16_t pcm[2 * XIAOTAI_PCMA_DOWN_MAX];
        size_t n = 0;
        xiaotai_media_bridge_downlink(&bridge, packet.data, packet.size, pcm, 2 * XIAOTAI_PCMA_DOWN_MAX, &n);
        report_level(s, pcm, n, false);
        if (s->speaker) write_samples(s, pcm, n);
        media_lock();
    }
    media_unlock();
    if (bridge.stats.frames_down && s->speaker && s->speaker->flush_frames)
        write_samples(s, NULL, s->speaker->flush_frames(s->speaker->self));
    xiaotai_media_bridge_close(&bridge);
    media_finished(s);
}

xiaotai_media_status_t media_audio_start(media_session_t *s)
{
    const xiaotai_audio_output_t *p = s->speaker;
    xiaotai_err_t err;
    if (s->mic) {
        if ((err = s->mic->open(s->mic->self))) return media_error(err);
        s->mic_open = true;
    }
    if (p) {
        if ((err = p->open(p->self))) return media_error(err);
        s->speaker_open = true;
        if ((err = apply(s))) return media_error(err);
        if (p->set_enabled) {
            if ((err = p->set_enabled(p->self, true))) return media_error(err);
            s->enabled = true;
        }
    }
    xiaotai_media_status_t result = s->mic ? media_spawn(s, "media_input", capture) : XIAOTAI_MEDIA_OK;
    if (!result && s->cfg.decode_audio) result = media_spawn(s, "media_output", playback);
    return result;
}

void media_audio_close(media_session_t *s)
{
    const xiaotai_audio_output_t *p = s->speaker;
    if (s->enabled && p->set_enabled(p->self, false)) s->io = true;
    if (s->speaker_open && p->close(p->self)) s->io = true;
    if (s->mic_open && s->mic->close(s->mic->self)) s->io = true;
    s->enabled = s->speaker_open = s->mic_open = false;
}
