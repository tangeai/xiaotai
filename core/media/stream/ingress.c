// SPDX-License-Identifier: MIT
/* These hooks run inside the common pipeline's admission lock. Each loan
 * remains pinned across the unlocked sink. Queue eviction cannot reuse it. */
#include "stream_internal.h"
#include "frame_input.h"

void xt_stream_peek(media_session_t *s, xiaotai_frame_kind_t kind)
{
    Stream *io = s->stream;
    media_lane_t *lane = &s->lanes[kind];
    if (s->io || (kind == XIAOTAI_FRAME_AUDIO && io->audio_changing)) return;
    if (kind == XIAOTAI_FRAME_VIDEO) {
        if (io->camera_changing || !atomic_load(&io->video_ready)) return;
        bool stale = io->video_ticket != atomic_load(&io->video_gate);
        if (stale || xiaotai_media_expired(tick(), io->image.timestamp_ms, 500) ||
            (io->need_key && !io->image.key)) {
            if (!stale) media_add(&s->diag.video_drops, 1);
            atomic_store(&io->video_ready, false);
            atomic_store(&io->key, true);
            io->need_key = true;
            return;
        }
        lane->frame = io->image;
        lane->ready = true;
        return;
    }
    for (unsigned i = 0; i < io->tx.slots; i++) {
        AudioBlock *b = audio_take(&io->tx);
        if (!b) return;
        if (b->ticket != atomic_load(&io->audio_gate)) {
            audio_release(&io->tx, b);
            continue;
        }
        if (xiaotai_media_expired(tick(), b->stamp, XIAOTAI_UPLINK_MAX_AGE_MS)) {
            media_add(&s->diag.audio_drops, 1);
            audio_release(&io->tx, b);
            continue;
        }
        io->loan = b;
        lane->frame = (xiaotai_media_frame_t){.format = b->format == OPUS   ? XIAOTAI_FRAME_OPUS_16K
                                                        : b->format == ALAW ? XIAOTAI_FRAME_ALAW_16K
                                                                            : XIAOTAI_FRAME_PCMA,
                                              .data = b->data,
                                              .size = b->size,
                                              .timestamp_ms = b->stamp};
        lane->ready = true;
        return;
    }
}

void xt_stream_retire(media_session_t *s, xiaotai_frame_kind_t kind, xiaotai_frame_result_t result)
{
    Stream *io = s->stream;
    if (kind == XIAOTAI_FRAME_VIDEO) {
        io->need_key = result != XIAOTAI_FRAME_OK;
        if (io->need_key) atomic_store(&io->key, true);
        atomic_store(&io->video_ready, false);
    } else {
        audio_release(&io->tx, io->loan);
        io->loan = NULL;
    }
}

static xiaotai_frame_result_t submit_audio(media_session_t *s, const xiaotai_media_frame_t *f)
{
    if (!s->cfg.decode_audio) return XIAOTAI_FRAME_INACTIVE;
    Stream *io = s->stream;
    bool opus = s->formats.down == XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS
                    ? f->format == XIAOTAI_FRAME_OPUS_16K
                    : s->formats.down != XIAOTAI_AUDIO_DOWN_PCMA_8K;
    if (f->key || f->size > AUDIO_MAX ||
        (opus ? f->format != XIAOTAI_FRAME_OPUS_16K
              : f->format != XIAOTAI_FRAME_PCMA || f->size > XIAOTAI_PCMA_DOWN_MAX))
        return XIAOTAI_FRAME_INVALID;
    int samples = opus ? opus_packet_get_nb_samples(f->data, (opus_int32)f->size, 16000) : (int)f->size * 2;
    if (samples <= 0 || (unsigned)samples > XIAOTAI_OPUS_16K_PACKET_MAX_SAMPLES ||
        (s->formats.down == XIAOTAI_AUDIO_DOWN_OPUS_16K && samples != XIAOTAI_OPUS_16K_DOWN_SAMPLES) ||
        (opus && opus_packet_get_nb_channels(f->data) != 1))
        return XIAOTAI_FRAME_INVALID;
    if (s->io) return XIAOTAI_FRAME_FAILED;
    if (io->flushing) return XIAOTAI_FRAME_AGAIN;
    AudioBlock *b = audio_reserve(&io->rx, (unsigned)samples);
    if (!b) return XIAOTAI_FRAME_AGAIN;
    if (atomic_exchange(&io->round_ended, false)) ++io->turn;
    b->ticket = atomic_load(&io->round);
    b->format = opus ? OPUS : PCMA;
    b->stamp = tick();
    b->media_ms = f->timestamp_ms;
    b->turn = io->turn;
    b->size = (unsigned)f->size;
    memcpy(b->data, f->data, f->size);
    audio_publish(&io->rx, b);
    xiaotai_signal_give(&io->rx_work);
    return XIAOTAI_FRAME_OK;
}

xiaotai_frame_result_t xt_stream_submit_locked(media_session_t *s, const xiaotai_media_frame_t *f, bool audio)
{
    if (f->format == XIAOTAI_FRAME_H265) return XIAOTAI_FRAME_INVALID;
    if (audio) return submit_audio(s, f);
    if (!s->cfg.down_video) {
        if (!s->lanes[XIAOTAI_FRAME_VIDEO].result) return XIAOTAI_FRAME_INACTIVE;
        return f->format == XIAOTAI_FRAME_H264 ? XIAOTAI_FRAME_OK : XIAOTAI_FRAME_INVALID;
    }
    if (s->submitting) return XIAOTAI_FRAME_AGAIN;
    s->submitting = true;
    media_unlock();
    xiaotai_frame_result_t result = xt_submit_jpeg(s->generation, f);
    media_lock();
    s->submitting = false;
    return result;
}

xiaotai_media_status_t xt_stream_flush_locked(media_session_t *s)
{
    xiaotai_media_status_t rc = XIAOTAI_MEDIA_OK;
    Stream *io = s->stream;
    io->flushing = true;
    ++io->turn;
    atomic_store(&io->round_ended, false);
    unsigned ticket = atomic_fetch_add(&io->round, 1) + 1;
    xiaotai_signal_give(&io->rx_work);
    while (!s->io && atomic_load(&io->applied) != ticket) media_pause_locked();
    if (s->io) rc = XIAOTAI_MEDIA_IO;
    io->flushing = false;
    return rc;
}

xiaotai_media_status_t xiaotai_media_playback_progress(uint64_t generation, bool end, bool *drained,
                                                       uint64_t *completed)
{
    if (!generation || !drained || !completed) return XIAOTAI_MEDIA_INVALID;
    uintptr_t a = (uintptr_t)drained, b = (uintptr_t)completed;
    if (a >= b ? a - b < sizeof(*completed) : b - a < sizeof(*drained)) return XIAOTAI_MEDIA_INVALID;
    media_session_t *s = NULL;
    xiaotai_media_status_t rc = xt_stream_lock(&s);
    if (rc) return rc;
    if (!s || s->phase != RUNNING || s->generation != generation || !s->cfg.playback)
        rc = XIAOTAI_MEDIA_STATE;
    else if (s->io)
        rc = XIAOTAI_MEDIA_IO;
    else {
        Stream *io = s->stream;
        if (end) {
            atomic_store(&io->round_ended, true);
            xiaotai_signal_give(&io->rx_work);
        }
        *drained = atomic_load(&io->round_ended) && xt_drained(io);
        *completed = s->mix.completed;
    }
    media_unlock();
    return rc;
}
