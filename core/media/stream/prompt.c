// SPDX-License-Identifier: MIT
/* One replaceable WAV and two immutable rings. The idle worker and the
 * active playback owner borrow exclusively. No second output or queue. */
#include "../src/pipeline.h"
#include "xiaotai/port/mem.h"
#include <errno.h>
#include <string.h>
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
#include "stream_internal.h"
#endif
/* Standalone codec replays also compile this file outside CMake. */
#if defined(XIAOTAI_MEDIA_REQUIRE_HAL) || __has_include("media_rings.h")
#include "media_rings.h"
#define MEDIA_HAS_RINGS 1
#endif

static RecSpeechAudio asset;
static uint32_t asset_key;
static bool draining_locked(void);

static bool lookup(uint32_t id, RecSpeechAudio *audio)
{
#ifdef MEDIA_HAS_RINGS
    if (id == XIAOTAI_MEDIA_PROMPT_RINGBACK)
        return !rec_prompt_wav_parse(ring_outgoing, sizeof ring_outgoing, audio);
    if (id == XIAOTAI_MEDIA_PROMPT_RINGTONE)
        return !rec_prompt_wav_parse(ring_incoming, sizeof ring_incoming, audio);
#endif
    if (!id || id != asset_key) return false;
    *audio = asset;
    return true;
}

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
    if (id >= XIAOTAI_MEDIA_PROMPT_BUILTIN_MIN) return XIAOTAI_MEDIA_INVALID;
    if (!id ? (wav || bytes) : (!wav || !bytes || bytes > REC_SPEECH_WAV_MAX)) return XIAOTAI_MEDIA_INVALID;
    media_session_t *s = NULL;
    xiaotai_media_status_t rc = xt_stream_lock(&s);
    if (rc) return rc;
    if (s && (s->phase != RUNNING || !s->cfg.playback))
        rc = XIAOTAI_MEDIA_STATE;
    else if ((media_prompt_busy_locked() && !draining_locked()) || (s && (s->mix.mixing || s->mix.mix_busy)))
        rc = XIAOTAI_MEDIA_BUSY;
    media_unlock();
    if (rc) return rc;
    RecSpeechAudio fresh = {0};
    if (id) {
        uint8_t *copy = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, bytes);
        if (!copy) return XIAOTAI_MEDIA_NO_MEMORY;
        memcpy(copy, wav, bytes);
        int err = rec_prompt_wav_parse(copy, bytes, &fresh);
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

xiaotai_media_status_t xiaotai_media_mix_start(uint64_t g, uint64_t prompt, uint32_t id, uint32_t gap)
{
    if (!g || !prompt || !id) return XIAOTAI_MEDIA_INVALID;
    media_session_t *s = NULL;
    xiaotai_media_status_t rc = xt_stream_lock(&s);
    if (rc) return rc;
    if (!s || s->phase != RUNNING || s->generation != g || !s->cfg.playback)
        rc = XIAOTAI_MEDIA_STATE;
    else {
        media_mix_t *io = &s->mix;
        if (prompt < io->prompt || (prompt == io->prompt && !io->mixing))
            rc = XIAOTAI_MEDIA_STATE;
        else if (prompt == io->prompt)
            rc = id == io->prompt_id && gap == io->gap_ms ? XIAOTAI_MEDIA_OK : XIAOTAI_MEDIA_INVALID;
        else if (io->mixing)
            rc = XIAOTAI_MEDIA_BUSY;
        else if (!lookup(id, &io->audio))
            rc = XIAOTAI_MEDIA_UNSUPPORTED;
        else {
            io->read = rec_speech_pcm;
            io->prompt = prompt;
            io->prompt_id = id;
            io->gap_ms = gap;
            io->gap_left = 0;
            io->position = 0;
            io->mixing = true;
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
            xiaotai_signal_give(&s->stream->rx_work);
#endif
        }
    }
    media_unlock();
    return rc;
}

xiaotai_media_status_t xiaotai_media_mix_cancel(uint64_t g, uint64_t prompt)
{
    if (!g || !prompt) return XIAOTAI_MEDIA_INVALID;
    media_session_t *s = NULL;
    xiaotai_media_status_t rc = xt_stream_lock(&s);
    if (rc) return rc;
    if (!s || s->generation != g || s->phase != RUNNING || !s->cfg.playback)
        rc = XIAOTAI_MEDIA_STATE;
    else if (prompt > s->mix.prompt)
        rc = XIAOTAI_MEDIA_INVALID;
    else if (prompt == s->mix.prompt)
        xt_mix_stop_locked(&s->mix);
    media_unlock();
    return rc;
}

/* The owner reserves the output before dropping the lock for setup. Once
 * published, only the worker touches the output and the borrowed samples.
 * Cancellation closes admission first, then joins the single submission. */
typedef enum { FREE, OPENING, PLAYING, CANCELING, DRAINING } prompt_phase_t;
typedef struct {
    prompt_phase_t phase;
    uint64_t generation;
    uint32_t id;
    xiaotai_media_prompt_options_t options;
    RecSpeechAudio audio;
    const xiaotai_audio_output_t *speaker;
    unsigned gain;
    xiaotai_task_t worker;
    bool initialized;
    xiaotai_signal_t wake, done;
    xiaotai_media_status_t result;
} idle_prompt_t;
static idle_prompt_t idle;

/* A stalled output still owns the device, but no longer borrows the WAV. */
static bool draining_locked(void)
{
    return idle.phase == DRAINING;
}

static xiaotai_media_status_t shutdown_output(void)
{
    const xiaotai_audio_output_t *p = idle.speaker;
    bool failed = p->set_enabled && p->set_enabled(p->self, false);
    xiaotai_err_t err = xt_output_close(p);
    if (!failed && err == XIAOTAI_ERR_BUSY) return XIAOTAI_MEDIA_BUSY;
    return failed || err ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK;
}

static bool set_gain(unsigned gain)
{
    const xiaotai_audio_output_t *p = idle.speaker;
    if (idle.gain == gain) return true;
    if (p->set_volume(p->self, (uint8_t)gain) || (p->set_muted && p->set_muted(p->self, !gain))) return false;
    idle.gain = gain;
    return true;
}

static unsigned effective_gain(void)
{
    media_lock();
    unsigned gain = media_gain_locked();
    media_unlock();
    return gain < idle.options.min_volume_pct ? idle.options.min_volume_pct : gain;
}

static xiaotai_media_status_t setup(void)
{
    /* Like the pipeline lock, these two binary signals live for the boot. */
    if (!idle.initialized) {
        if (xiaotai_signal_init(&idle.wake)) return XIAOTAI_MEDIA_NO_MEMORY;
        if (xiaotai_signal_init(&idle.done)) {
            xiaotai_signal_deinit(&idle.wake);
            return XIAOTAI_MEDIA_NO_MEMORY;
        }
        idle.initialized = true;
    }
    (void)xiaotai_signal_take(&idle.wake, 0);
    (void)xiaotai_signal_take(&idle.done, 0);
    xiaotai_media_status_t status = xt_pending_close();
    if (status) return status;
    const xiaotai_audio_output_t *p = MEDIA_HAS_DEVICES ? xiaotai_hal_audio_output(0) : NULL;
    if (!p || !p->open || !p->close || !p->set_volume || !p->write ||
        p->desc.rate_hz != REC_SPEECH_RATE || p->desc.encoding != XIAOTAI_AUDIO_PCM16 ||
        !p->desc.channels || p->desc.channels > XIAOTAI_AUDIO_CHANNELS_MAX)
        return XIAOTAI_MEDIA_UNSUPPORTED;
    xiaotai_err_t err = xt_output_open(p);
    if (err) return err == XIAOTAI_ERR_TIMEOUT ? XIAOTAI_MEDIA_IO : media_error(err);
    idle.speaker = p;
    idle.gain = UINT32_MAX;
    if (!set_gain(effective_gain()) || (p->set_enabled && p->set_enabled(p->self, true))) {
        (void)shutdown_output();
        return XIAOTAI_MEDIA_IO;
    }
    return XIAOTAI_MEDIA_OK;
}

static bool canceled(void)
{
    media_lock();
    bool stop = idle.phase == CANCELING || draining_locked();
    media_unlock();
    return stop;
}

/* Bound scratch space independently of channel count. Even a paced
 * device can have a deep FIFO. Admit at most one period ahead of time. */
static xiaotai_media_status_t render(void)
{
    const xiaotai_audio_output_t *p = idle.speaker;
    unsigned channels = p->desc.channels;
    size_t limit = XIAOTAI_MEDIA_BOARD_FRAME / channels;
    if (p->info.max_write_frames && p->info.max_write_frames < limit) limit = p->info.max_write_frames;
    int16_t pcm[XIAOTAI_MEDIA_BOARD_FRAME];
    uint32_t plays = idle.options.repeat_count;
    size_t pos = 0;
    uint64_t silence = 0;
    bool finished = false;
    int64_t deadline = xiaotai_time_us();
    while (!canceled()) {
        size_t n;
        if (silence) {
            n = silence < limit ? (size_t)silence : limit;
            silence -= n;
            memset(pcm, 0, n * sizeof(*pcm));
        } else if (finished) {
            break;
        } else {
            /* Only PCM conversion borrows the asset. Never hold this fence
             * across a device call, even when the driver stalls. */
            media_lock();
            if (idle.phase == CANCELING || draining_locked()) {
                media_unlock();
                break;
            }
            n = rec_speech_pcm(&idle.audio, pos, pcm, limit);
            const size_t total = idle.audio.output_samples;
            media_unlock();
            if (!n) return XIAOTAI_MEDIA_IO;
            pos += n;
            if (pos == total) {
                pos = 0;
                finished = plays && !--plays;
                if (!finished) silence = 16ull * idle.options.gap_ms;
                else if (p->flush_frames) silence = p->flush_frames(p->self);
            }
        }
        if (!set_gain(effective_gain())) return XIAOTAI_MEDIA_IO;
        if (!idle.gain) memset(pcm, 0, n * sizeof(*pcm));
        if (channels > 1)
            for (size_t i = n * channels; i-- > 0;) pcm[i] = pcm[i / channels];
        if (canceled()) break;
        size_t bytes = n * channels * sizeof(*pcm);
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
        if (xiaotai_hal_audio_write_timed(p, pcm, bytes, 100)) return XIAOTAI_MEDIA_IO;
#else
        if (p->write(p->self, pcm, bytes)) return XIAOTAI_MEDIA_IO;
#endif
        deadline += (int64_t)n * 1000000 / REC_SPEECH_RATE;
        int64_t now = xiaotai_time_us();
        if (deadline > now)
            (void)xiaotai_signal_take(&idle.wake, (uint32_t)((deadline - now + 999) / 1000));
        else if (now - deadline > 1000)
            deadline = now;
    }
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t finish_prompt(void)
{
    xiaotai_media_status_t rc = render();
    xiaotai_media_status_t close = shutdown_output();
    media_lock();
    idle.result = rc ? rc : close;
    if (idle.phase == CANCELING) xiaotai_signal_give(&idle.done);
    idle.audio = (RecSpeechAudio){0};
    idle.phase = FREE;
    media_prompt_reserve_locked(false);
    media_unlock();
    return rc ? rc : close;
}

static void worker(void *arg)
{
    (void)arg;
    (void)xiaotai_signal_take(&idle.wake, XIAOTAI_WAIT_FOREVER);
    (void)finish_prompt();
    xiaotai_task_exit();
}

static bool reentrant_locked(void)
{
    return idle.phase == OPENING || idle.phase == CANCELING ||
           (idle.phase == PLAYING && xiaotai_task_is_current(&idle.worker));
}

static xiaotai_media_status_t start_locked(uint64_t gen, uint32_t id, xiaotai_media_prompt_options_t opts)
{
    if (reentrant_locked()) return XIAOTAI_MEDIA_BUSY;
    if (gen && gen < idle.generation) return XIAOTAI_MEDIA_STATE;
    if (gen && gen == idle.generation) {
        if (idle.phase != PLAYING) return XIAOTAI_MEDIA_STATE;
        return id == idle.id && opts.repeat_count == idle.options.repeat_count &&
               opts.gap_ms == idle.options.gap_ms && opts.min_volume_pct == idle.options.min_volume_pct
                   ? XIAOTAI_MEDIA_OK : XIAOTAI_MEDIA_INVALID;
    }
    if (idle.phase != FREE) return XIAOTAI_MEDIA_BUSY;
    if (!lookup(id, &idle.audio)) return XIAOTAI_MEDIA_UNSUPPORTED;
    media_prompt_reserve_locked(true);
    idle.phase = OPENING;
    idle.options = opts;
    idle.id = id;
    media_unlock();
    xiaotai_media_status_t rc = setup();
    if (!rc && !gen) {
        rc = finish_prompt();
        media_lock();
        return rc;
    }
    if (!rc) {
        const xiaotai_task_config_t task = {
            .name = "media_prompt", .entry = worker, .stack_bytes = 6144,
            .stack = xiaotai_mem_has_external() ? XIAOTAI_MEM_BULK : XIAOTAI_MEM_INTERNAL,
            .priority = 5, .core = XIAOTAI_CORE_ANY};
        if (xiaotai_task_create(&task, &idle.worker)) {
            (void)shutdown_output();
            rc = XIAOTAI_MEDIA_NO_MEMORY;
        }
    }
    media_lock();
    if (rc) {
        idle.phase = FREE;
        media_prompt_reserve_locked(false);
        idle.audio = (RecSpeechAudio){0};
    } else {
        idle.generation = gen;
        idle.phase = PLAYING;
        xiaotai_signal_give(&idle.wake);
    }
    return rc;
}

static xiaotai_media_status_t start_prompt(uint64_t gen, uint32_t id, xiaotai_media_prompt_options_t opts)
{
    if (!id || opts.min_volume_pct > 100) return XIAOTAI_MEDIA_INVALID;
    media_session_t *s;
    xiaotai_media_status_t rc = xt_stream_lock(&s);
    if (rc) return rc;
    rc = s ? XIAOTAI_MEDIA_STATE : start_locked(gen, id, opts);
    media_unlock();
    return rc;
}

xiaotai_media_status_t xiaotai_media_play_prompt(uint32_t id)
{
    return start_prompt(0, id, (xiaotai_media_prompt_options_t){.repeat_count = 1});
}

xiaotai_media_status_t xiaotai_media_prompt_start(uint64_t gen, uint32_t id,
                                                 const xiaotai_media_prompt_options_t *opts)
{
    if (!gen) return XIAOTAI_MEDIA_INVALID;
    return start_prompt(gen, id, opts ? *opts : (xiaotai_media_prompt_options_t){0});
}

xiaotai_media_status_t xiaotai_media_prompt_cancel(uint64_t gen)
{
    if (!gen) return XIAOTAI_MEDIA_INVALID;
    media_session_t *s;
    xiaotai_media_status_t rc = xt_stream_lock(&s);
    if (rc) return rc;
    if (reentrant_locked())
        rc = XIAOTAI_MEDIA_BUSY;
    else if (gen > idle.generation)
        rc = XIAOTAI_MEDIA_INVALID;
    else if (gen == idle.generation && idle.phase == PLAYING) {
        idle.phase = CANCELING;
        xiaotai_signal_give(&idle.wake);
        media_unlock();
        /* One timed write (100 ms) plus shutdown. A late worker may
         * finish the device close, never submit or read another block. */
        (void)xiaotai_signal_take(&idle.done, 200);
        media_lock();
        if (idle.phase == CANCELING) {
            idle.phase = DRAINING;
            idle.audio = (RecSpeechAudio){0};
            rc = XIAOTAI_MEDIA_BUSY;
        } else {
            rc = idle.result;
        }
    }
    media_unlock();
    return rc;
}
