// SPDX-License-Identifier: MIT
/* This backend has no session controller or frame entry points of its own.
 * The shared pipeline admits each generation, pins sinks and joins tasks. */
#include "stream_internal.h"
#include "canvas.h"

static bool pending_canvas;
static const xiaotai_audio_input_t *pending_mic;
static const xiaotai_audio_output_t *pending_speaker;

xiaotai_media_status_t xt_pending_close(void)
{
    xiaotai_err_t rc = XIAOTAI_OK;
    if (pending_canvas) {
        if (xt_canvas_close()) return XIAOTAI_MEDIA_BUSY;
        pending_canvas = false;
    }
    if (pending_speaker) {
        rc = pending_speaker->close(pending_speaker->self);
        if (rc == XIAOTAI_ERR_BUSY) return XIAOTAI_MEDIA_BUSY;
        pending_speaker = NULL;
    }
    if (pending_mic) {
        xiaotai_err_t result = pending_mic->close(pending_mic->self);
        if (result == XIAOTAI_ERR_BUSY) return XIAOTAI_MEDIA_BUSY;
        pending_mic = NULL;
        if (!rc) rc = result;
    }
    return rc ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK;
}

bool xt_formats_valid(xiaotai_media_audio_pair_t pair, xiaotai_h264_profile_t profile)
{
    if ((unsigned)profile > XIAOTAI_H264_VOIP &&
        ((unsigned)profile < XIAOTAI_H264_HD_WIDE || (unsigned)profile > XIAOTAI_H264_HD_PORTRAIT))
        return false;
    if (pair.down == XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS)
        return pair.up == XIAOTAI_AUDIO_UP_PCMA_8K;
    if (pair.up == XIAOTAI_AUDIO_UP_ALAW_16K) return pair.down == XIAOTAI_AUDIO_DOWN_OPUS_16K;
    return (pair.up == XIAOTAI_AUDIO_UP_PCMA_8K || pair.up == XIAOTAI_AUDIO_UP_OPUS_16K) &&
           (pair.down == XIAOTAI_AUDIO_DOWN_PCMA_8K || pair.down == XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET);
}

bool xt_formats_symmetric(xiaotai_media_audio_pair_t f)
{
    return (f.up == XIAOTAI_AUDIO_UP_PCMA_8K && f.down == XIAOTAI_AUDIO_DOWN_PCMA_8K) ||
           (f.up == XIAOTAI_AUDIO_UP_OPUS_16K && f.down == XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET);
}

static bool buffers(AudioQueue *q, AudioBlock **out, unsigned count)
{
    *out = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, count, sizeof(**out));
    return *out && audio_queue_init(q, *out, count);
}

static unsigned budget(const media_session_t *s)
{
    if (s->policy == XIAOTAI_PLAYBACK_BURST) return xiaotai_mem_has_external() ? 20000 : PLAYOUT_MS;
    return s->policy == XIAOTAI_PLAYBACK_CONTINUOUS ? PLAYOUT_MS : XIAOTAI_LIVE_RX_MS;
}

/* Selection is allowed only before start. A microphone alone does not
 * depend on a camera worker, a signal, or completion of camera teardown. */
xiaotai_media_status_t xt_select_camera(media_session_t *s, const xiaotai_camera_t *cam)
{
    if (!cam) return XIAOTAI_MEDIA_UNSUPPORTED;
    if (xt_camera_busy()) return XIAOTAI_MEDIA_BUSY;
    Stream *io = s->stream;
    if (!io->camera_signal) {
        if (xiaotai_signal_init(&io->camera_work)) return XIAOTAI_MEDIA_NO_MEMORY;
        io->camera_signal = true;
        atomic_store(&io->video_gate, REVISION);
    }
    s->camera = cam;
    return XIAOTAI_MEDIA_OK;
}

xiaotai_media_status_t media_audio_prepare(media_session_t *s)
{
    if (s->cfg.playback && xt_output_terminal()) return XIAOTAI_MEDIA_IO;
    xiaotai_media_status_t prev = xt_pending_close();
    if (prev) return prev;
    Stream *io = s->stream = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*io));
    if (!io) return XIAOTAI_MEDIA_NO_MEMORY;
    io->owner = s;
    if (xiaotai_signal_init(&io->rx_work)) return XIAOTAI_MEDIA_NO_MEMORY;
    io->ready = true;
    int err;
    if (s->cfg.capture) {
        const xiaotai_audio_input_t *mic = s->mic = xiaotai_hal_audio_input(0);
        if (!mic || !mic->open || !mic->read || !mic->close) return XIAOTAI_MEDIA_UNSUPPORTED;
        io->tx_init = buffers(&io->tx, &io->blocks_tx, XIAOTAI_UPLINK_SLOTS);
        if (!io->tx_init) return XIAOTAI_MEDIA_NO_MEMORY;
        if (s->formats.up == XIAOTAI_AUDIO_UP_OPUS_16K) {
            io->encoder = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &err);
            if (!io->encoder) return XIAOTAI_MEDIA_NO_MEMORY;
            if (opus_encoder_ctl(io->encoder, OPUS_SET_BITRATE(24000)) ||
                opus_encoder_ctl(io->encoder, OPUS_SET_COMPLEXITY(3)) ||
                opus_encoder_ctl(io->encoder, OPUS_SET_DTX(0)))
                return XIAOTAI_MEDIA_IO;
        }
    }
    if (s->cfg.playback) {
        const xiaotai_audio_output_t *p = s->speaker = xiaotai_hal_audio_output(0);
        if (!p || !p->open || !p->close || !p->set_volume || !p->set_muted || !p->set_enabled)
            return XIAOTAI_MEDIA_UNSUPPORTED;
    }
    if (s->cfg.decode_audio) {
        if (s->formats.down != XIAOTAI_AUDIO_DOWN_PCMA_8K) {
            io->decoder = opus_decoder_create(16000, 1, &err);
            if (!io->decoder) return XIAOTAI_MEDIA_NO_MEMORY;
        }
        unsigned slots = XIAOTAI_LIVE_RX_SLOTS;
        if (s->policy != XIAOTAI_PLAYBACK_DEFAULT) {
            unsigned min_slots = budget(s) / 20;
            slots = min_slots > XIAOTAI_AI_PACKET_CAPACITY ? min_slots : XIAOTAI_AI_PACKET_CAPACITY;
        }
        io->rx_init = buffers(&io->rx, &io->blocks_rx, slots);
        if (!io->rx_init) return XIAOTAI_MEDIA_NO_MEMORY;
    }
    if (s->cfg.video) {
        xiaotai_media_status_t status = xt_select_camera(s, xiaotai_hal_camera(0));
        if (status) return status;
    }
    xt_local_prepare(s->generation, &s->cfg);
    return XIAOTAI_MEDIA_OK;
}

xiaotai_err_t xt_stream_dispose(media_session_t *s)
{
    Stream *io = s->stream;
    if (!io) return XIAOTAI_OK;
    xiaotai_err_t rc = xt_sense_stop(1500) ? XIAOTAI_FAIL : XIAOTAI_OK;
    if (io->canvas_open && xt_canvas_close()) {
        /* Keep the decoder and its loans quarantined. A future prepare
         * must successfully reap the previous owner before opening. */
        pending_canvas = true;
        rc = XIAOTAI_FAIL;
    }
    if (io->encoder) opus_encoder_destroy(io->encoder);
    if (io->decoder) opus_decoder_destroy(io->decoder);
    if (io->tx_init) audio_queue_deinit(&io->tx);
    if (io->rx_init) audio_queue_deinit(&io->rx);
    if (io->ready) xiaotai_signal_deinit(&io->rx_work);
    if (io->camera_signal) xiaotai_signal_deinit(&io->camera_work);
    xiaotai_mem_free(io->blocks_tx);
    xiaotai_mem_free(io->blocks_rx);
    xiaotai_mem_free(io->picture);
    xiaotai_mem_free(io);
    s->stream = NULL;
    return rc;
}

void xt_stream_level(media_session_t *s)
{
    atomic_store(&s->stream->output, s->volume | (s->muted ? OUTPUT_MUTED : 0));
    xiaotai_signal_give(&s->stream->rx_work);
}

void xt_stream_gate(media_session_t *s, bool transmit)
{
    Stream *io = s->stream;
    unsigned old = atomic_load(&io->audio_gate);
    atomic_store(&io->audio_gate, ((old + REVISION) & ~SEND) | (transmit ? SEND : 0));
    if (io->loan && !s->lanes[XIAOTAI_FRAME_AUDIO].busy) {
        audio_release(&io->tx, io->loan);
        io->loan = NULL;
    }
}

xiaotai_media_status_t media_refresh_capture_locked(media_session_t *s)
{
    return s->io ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK;
}

void xt_stream_key(media_session_t *s)
{
    atomic_store(&s->stream->key, true);
}

static void capture(void *arg)
{
    media_session_t *s = arg;
    media_lock();
    while (s->phase == STARTING) media_wait_locked(MEDIA_INPUT, XIAOTAI_WAIT_FOREVER);
    bool run = s->phase == RUNNING;
    media_unlock();
    if (run) xt_pcm_capture(s->stream);
    media_finished(s);
}

static void playback(void *arg)
{
    media_session_t *s = arg;
    media_lock();
    while (s->phase == STARTING) media_wait_locked(MEDIA_OUTPUT, XIAOTAI_WAIT_FOREVER);
    bool run = s->phase == RUNNING || s->phase == STOPPING;
    media_unlock();
    if (run) xt_pcm_playback(s->stream);
    media_finished(s);
}

/* Reset the attempt before either worker can observe it. If audio failed
 * after the camera acknowledged startup, stop remains set until this point. */
xiaotai_media_status_t xt_stream_begin(media_session_t *s)
{
    Stream *io = s->stream;
    xiaotai_media_status_t status = xt_pending_close();
    if (status) return status;
    if (s->camera && xt_camera_busy()) return XIAOTAI_MEDIA_BUSY;
    io->local = xt_local_enabled(s->generation);
    io->observing = io->gate == XIAOTAI_MEDIA_CAMERA_OBSERVE;
    atomic_store(&io->stopped, false);
    atomic_store(&io->camera_ack, 0);
    atomic_store(&io->draining, false);
    atomic_store(&io->video_ready, false);
    atomic_store(&io->round, 1);
    atomic_store(&io->applied, 1);
    atomic_store(&io->round_ended, false);
    atomic_store(&io->dac_tail_ms, tick());
    io->need_key = true;
    io->priming = s->policy == XIAOTAI_PLAYBACK_CONTINUOUS;
    if (io->encoder) (void)opus_encoder_ctl(io->encoder, OPUS_RESET_STATE);
    if (io->decoder) (void)opus_decoder_ctl(io->decoder, OPUS_RESET_STATE);
    xt_stream_level(s);
    xt_stream_gate(s, s->cfg.transmit);
    if (io->rx_init &&
        !audio_queue_reset(&io->rx, io->rx.slots, budget(s) * 16, s->policy == XIAOTAI_PLAYBACK_BURST))
        return XIAOTAI_MEDIA_IO;
    if (io->tx_init && !audio_queue_reset(&io->tx, io->tx.slots, PCM_COUNT * io->tx.slots, false))
        return XIAOTAI_MEDIA_IO;
    return XIAOTAI_MEDIA_OK;
}

xiaotai_media_status_t media_audio_start(media_session_t *s)
{
    Stream *io = s->stream;
    xiaotai_media_status_t status = XIAOTAI_MEDIA_OK;
    if (s->mic) {
        xiaotai_err_t rc = XIAOTAI_ERR_NOT_SUPPORTED;
#if defined(XT_WAKE_MODEL) && defined(XIAOTAI_HAL_AUDIO_TIMING) && XIAOTAI_HAL_AUDIO_TIMING
        /* Local scoring consumes the original speech envelope. Never use
         * this path for calls, transmission or playback. */
        if (io->local && !s->speaker && !s->cfg.transmit && xt_local_scoring(s->generation))
            rc = xiaotai_hal_audio_open_unprocessed(s->mic);
#endif
        if (rc == XIAOTAI_ERR_NOT_SUPPORTED) rc = s->mic->open(s->mic->self);
        if (rc) return media_error(rc);
        s->mic_open = true;
    }
    if (s->speaker) {
        const xiaotai_audio_output_t *p = s->speaker;
        xiaotai_err_t rc = xt_output_open(p);
        if (rc) return media_error(rc);
        s->speaker_open = true;
        unsigned volume = stream_gain(io);
        if (p->set_volume(p->self, (uint8_t)volume) || p->set_muted(p->self, !volume) ||
            p->set_enabled(p->self, true))
            return XIAOTAI_MEDIA_IO;
    }
    if (s->cfg.decode_audio) status = media_spawn(s, "media_output", playback);
    if (!status && s->mic) status = media_spawn(s, "media_input", capture);
    return status;
}

void xt_stream_started(media_session_t *s, xiaotai_media_status_t status)
{
    if (!status)
        xt_local_start();
    else {
        atomic_store(&s->stream->stopped, true);
        if (s->stream->camera_signal) xiaotai_signal_give(&s->stream->camera_work);
    }
}

xiaotai_err_t xt_output_close(const xiaotai_audio_output_t *p)
{
    xiaotai_err_t rc = p->close(p->self);
    if (rc == XIAOTAI_ERR_BUSY) pending_speaker = p;
    return rc;
}

void media_audio_close(media_session_t *s)
{
    if (s->speaker_open) {
        const xiaotai_audio_output_t *p = s->speaker;
        if (p->set_enabled(p->self, false)) s->io = true;
        if (xt_output_close(p)) s->io = true;
        s->speaker_open = false;
    }
    if (s->mic_open) {
        xiaotai_err_t rc = s->mic->close(s->mic->self);
        if (rc == XIAOTAI_ERR_BUSY) pending_mic = s->mic;
        if (rc) s->io = true;
        s->mic_open = false;
    }
}

bool xt_drained(const Stream *io)
{
    return !atomic_load(&io->rx.samples) && !atomic_load(&io->playing) &&
           atomic_load(&io->applied) == atomic_load(&io->round) &&
           (int32_t)(tick() - atomic_load(&io->dac_tail_ms)) >= 0;
}

/* Fence sources before joining sinks. Playback can still drain. */
void media_stream_quiesce_locked(media_session_t *s)
{
    Stream *io = s->stream;
    atomic_store(&io->draining, true);
    if (io->camera_signal) {
        atomic_fetch_add(&io->video_gate, REVISION);
        xiaotai_signal_give(&io->camera_work);
    }
}

void xt_stream_stop_locked(media_session_t *s)
{
    Stream *io = s->stream;
    atomic_store(&io->round_ended, true);
    xiaotai_signal_give(&io->rx_work);
    if (s->deadline > 0 && s->cfg.decode_audio && s->workers) {
        while (!s->io && !xt_drained(io)) {
            if (xiaotai_time_us() >= s->deadline) {
                s->timeout = true;
                break;
            }
            /* The DAC tail expires without a callback. */
            int32_t tail = (int32_t)(atomic_load(&io->dac_tail_ms) - tick());
            int64_t left = s->deadline - xiaotai_time_us();
            if (left > 0) {
                uint32_t ms = (uint32_t)((left + 999) / 1000);
                uint32_t check = tail > 0 ? (uint32_t)tail : 20;
                media_wait_locked(MEDIA_CONTROL, ms < check ? ms : check);
            }
        }
    }
    atomic_store(&io->stopped, true);
    if (io->camera_signal) xiaotai_signal_give(&io->camera_work);
    xiaotai_signal_give(&io->rx_work);
}

void xt_stream_metrics(media_session_t *s)
{
    Stream *io = s->stream;
    media_add(&s->diag.audio_drops, atomic_exchange(&io->rx.evicted, 0));
    media_add(&s->diag.audio_drops, atomic_exchange(&io->tx.evicted, 0));
    media_add(&s->diag.audio_drops, atomic_exchange(&io->tx.rejected, 0));
}
