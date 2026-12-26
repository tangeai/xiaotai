// SPDX-License-Identifier: MIT
/* One copied asset, selected by the serial control owner. The render task
 * borrows it only while pinned to a live mix. No queue or second output. */
#include "stream_internal.h"

static RecSpeechAudio asset;
static uint32_t asset_key;

static void release(RecSpeechAudio *a)
{
    if (a->storage) {
        volatile uint8_t *p = a->storage;
        for (size_t i = 0; i < a->bytes; i++) p[i] = 0;
        xiaotai_mem_free(a->storage);
    }
    *a = (RecSpeechAudio){0};
}

xiaotai_media_status_t xiaotai_media_load_prompt(uint32_t id, const uint8_t *wav, size_t bytes)
{
    if (!id ? (wav || bytes) : (!wav || !bytes || bytes > REC_SPEECH_WAV_MAX)) return XIAOTAI_MEDIA_INVALID;
    media_session_t *s = NULL;
    xiaotai_media_status_t rc = xt_stream_lock(&s);
    if (rc) return rc;
    if (s && (s->phase != RUNNING || !s->cfg.playback))
        rc = XIAOTAI_MEDIA_STATE;
    else if (s && (s->stream->mixing || s->stream->mix_busy))
        rc = XIAOTAI_MEDIA_BUSY;
    media_unlock();
    if (rc) return rc;
    RecSpeechAudio fresh = {0};
    if (id) {
        uint8_t *copy = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, bytes);
        if (!copy) return XIAOTAI_MEDIA_NO_MEMORY;
        memcpy(copy, wav, bytes);
        int err = rec_speech_wav_parse(copy, bytes, &fresh);
        fresh.storage = copy;
        fresh.bytes = bytes;
        if (err) {
            release(&fresh);
            return err == -ENOTSUP ? XIAOTAI_MEDIA_UNSUPPORTED : XIAOTAI_MEDIA_INVALID;
        }
    }
    release(&asset);
    asset = fresh;
    asset_key = id;
    return XIAOTAI_MEDIA_OK;
}

xiaotai_media_status_t xt_play_asset(uint32_t id, unsigned volume, bool mute)
{
    if (id != asset_key) return XIAOTAI_MEDIA_UNSUPPORTED;
    xiaotai_media_status_t status = xt_pending_close();
    if (status) return status;
    const xiaotai_audio_output_t *p = xiaotai_hal_audio_output(0);
    if (!p || !p->open || !p->close || !p->set_volume || !p->set_muted || !p->set_enabled)
        return XIAOTAI_MEDIA_UNSUPPORTED;
    xiaotai_err_t rc = p->open(p->self);
    if (rc) return media_error(rc);
    if (p->set_volume(p->self, (uint8_t)volume) || p->set_muted(p->self, mute || !volume) ||
        p->set_enabled(p->self, true))
        status = XIAOTAI_MEDIA_IO;
    int16_t block[PCM_COUNT];
    size_t at = 0;
    unsigned limit = p->info.max_write_frames;
    if (!limit || limit > PCM_COUNT) limit = PCM_COUNT;
    while (!status && at < asset.output_samples) {
        size_t n = rec_speech_pcm(&asset, at, block, limit);
        if (!n || xiaotai_hal_audio_write_timed(p, block, n * sizeof(*block), 100)) status = XIAOTAI_MEDIA_IO;
        at += n;
    }
    memset(block, 0, sizeof(block));
    unsigned remaining = p->flush_frames ? p->flush_frames(p->self) : 0;
    while (!status && remaining) {
        unsigned n = remaining < limit ? remaining : limit;
        if (xiaotai_hal_audio_write_timed(p, block, n * sizeof(*block), 100)) status = XIAOTAI_MEDIA_IO;
        remaining -= n;
    }
    if (p->set_enabled(p->self, false)) status = XIAOTAI_MEDIA_IO;
    if (xt_output_close(p)) status = XIAOTAI_MEDIA_IO;
    return status;
}

xiaotai_media_status_t xiaotai_media_mix_start(uint64_t g, uint64_t prompt, uint32_t id, uint32_t gap)
{
    if (!g || !prompt || !id) return XIAOTAI_MEDIA_INVALID;
    media_session_t *s = NULL;
    xiaotai_media_status_t rc = xt_stream_lock(&s);
    if (rc) return rc;
    if (!s || s->phase != RUNNING || s->generation != g || !s->cfg.playback)
        rc = XIAOTAI_MEDIA_STATE;
    else {
        Stream *io = s->stream;
        if (prompt < io->prompt || (prompt == io->prompt && !io->mixing))
            rc = XIAOTAI_MEDIA_STATE;
        else if (prompt == io->prompt)
            rc = id == io->prompt_id && gap == io->gap_ms ? XIAOTAI_MEDIA_OK : XIAOTAI_MEDIA_INVALID;
        else if (io->mixing)
            rc = XIAOTAI_MEDIA_BUSY;
        else if (id != asset_key)
            rc = XIAOTAI_MEDIA_UNSUPPORTED;
        else {
            io->prompt = prompt;
            io->prompt_id = id;
            io->gap_ms = gap;
            io->gap_left = 0;
            io->position = 0;
            io->mixing = true;
            xiaotai_signal_give(&io->rx_work);
        }
    }
    media_unlock();
    return rc;
}

void xt_mix_stop_locked(Stream *io)
{
    io->mixing = false;
    while (io->mix_busy) media_pause_locked();
}

xiaotai_media_status_t xiaotai_media_mix_cancel(uint64_t g, uint64_t prompt)
{
    if (!g || !prompt) return XIAOTAI_MEDIA_INVALID;
    media_session_t *s = NULL;
    xiaotai_media_status_t rc = xt_stream_lock(&s);
    if (rc) return rc;
    if (!s || s->generation != g || s->phase != RUNNING || !s->cfg.playback)
        rc = XIAOTAI_MEDIA_STATE;
    else if (prompt > s->stream->prompt)
        rc = XIAOTAI_MEDIA_INVALID;
    else if (prompt == s->stream->prompt)
        xt_mix_stop_locked(s->stream);
    media_unlock();
    return rc;
}

/* Pin only one device write at a time. Neither cancellation nor a change
 * of generation may return while a write still refers to this asset. */
bool xt_mix_block(Stream *io, int16_t *pcm, unsigned count)
{
    media_lock();
    bool active = io->mixing;
    if (active) io->mix_busy = true;
    media_unlock();
    if (!active) return false;
    unsigned at = 0;
    int16_t voice[PCM_COUNT];
    /* Do not retire samples or silence until the device accepts the block. */
    uint64_t gap = io->gap_left;
    size_t pos = io->position;
    io->wrapped = false;
    while (at < count) {
        if (gap) {
            unsigned n = gap < count - at ? (unsigned)gap : count - at;
            gap -= n;
            at += n;
            continue;
        }
        unsigned n = (unsigned)rec_speech_pcm(&asset, pos, voice, count - at);
        if (!n) break;
        for (unsigned i = 0; i < n; i++) pcm[at + i] = (int16_t)(((int)pcm[at + i] + voice[i]) / 2);
        at += n;
        pos += n;
        if (pos == asset.output_samples) {
            io->wrapped = true;
            pos = 0;
            gap = 16ull * io->gap_ms;
        }
    }
    io->pending_gap = gap;
    io->pending_position = pos;
    return true;
}

void xt_mix_done(Stream *io, bool ok)
{
    media_lock();
    if (ok) {
        io->position = io->pending_position;
        io->gap_left = io->pending_gap;
        if (io->wrapped) io->completed = io->prompt;
    }
    io->mix_busy = false;
    media_unlock();
}
