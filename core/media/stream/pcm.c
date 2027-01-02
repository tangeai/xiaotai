// SPDX-License-Identifier: MIT
#include "stream_internal.h"
#include "../src/audio_meter.h"
#include "xiaotai/media_frame.h"
#include "xiaotai_audio_buffer.h"
#include "xiaotai_audio_pause.h"

static void reset_input(Stream *s, xiaotai_media_down2_t *down)
{
    xiaotai_media_down2_reset(down);
    if (s->encoder) (void)opus_encoder_ctl(s->encoder, OPUS_RESET_STATE);
}

void xt_pcm_capture(void *ctx)
{
    Stream *s = ctx;
    media_session_t *session = s->owner;
    const xiaotai_audio_input_t *mic = session->mic;
    uint32_t previous_loss = 0;
    bool baseline = false;
    _Static_assert(PCM_COUNT == 16000 / 50, "One 20 ms mono Opus packet per capture period");
    int16_t pcm[PCM_COUNT], reduced[PCM_COUNT / 2];
    xiaotai_media_down2_t down = {0};
    unsigned previous = UINT32_MAX, sequence = 0;
    int64_t floor = xiaotai_time_us(), last = floor;
    while (!atomic_load(&s->stopped) && !atomic_load(&s->draining)) {
        unsigned gate = atomic_load(&s->audio_gate);
        if (gate != previous) {
            previous = gate;
            floor = xiaotai_time_us();
            reset_input(s, &down);
            baseline = false;
        }
        size_t bytes = 0;
        int rc = mic->read(mic->self, pcm, sizeof(pcm), &bytes);
        if (atomic_load(&s->stopped)) break;
        int64_t now = xiaotai_time_us();
        if (rc || bytes != sizeof(pcm)) {
            media_lock();
            media_add(&session->diag.audio_read_errors, 1);
            media_unlock();
            if (now - last >= 2000000) {
                stream_fail(s, -ETIMEDOUT);
                break;
            }
            if (rc != XIAOTAI_ERR_TIMEOUT) {
                media_lock();
                if (!atomic_load(&s->stopped) && !atomic_load(&s->draining) &&
                    gate == atomic_load(&s->audio_gate))
                    media_wait_locked(MEDIA_INPUT, 2);
                media_unlock();
            }
            ++sequence;
            continue;
        }
        xiaotai_audio_read_info_t info;
        if (xiaotai_hal_audio_read_info(mic, &info)) {
            stream_fail(s, -EIO);
            break;
        }
        ++sequence;
        int64_t pts = (int64_t)info.timestamp_us;
        if (now - pts > 250000 || pts > now + 50000 || pts < floor) {
            if (now - last >= 2000000) {
                stream_fail(s, -ESTALE);
                break;
            }
            continue;
        }
        last = now;
        if (gate != atomic_load(&s->audio_gate)) continue;
        xiaotai_audio_stats_t stats = {0};
        if (mic->stats) mic->stats(mic->self, &stats);
        media_lock();
        if (gate != atomic_load(&s->audio_gate) || session->phase != RUNNING) {
            media_unlock();
            continue;
        }
        if (baseline) media_add(&session->diag.capture_overruns, (uint32_t)(stats.overruns - previous_loss));
        previous_loss = stats.overruns;
        baseline = true;
        measure(&session->input_energy, &session->diag.input_samples, &session->diag.input_rms, pcm, PCM_COUNT);
        media_unlock();
        if (s->local) {
            const xt_pcm_observation_t observation = {
                .pcm = pcm,
                .pts_us = info.timestamp_us,
                .sequence = sequence,
                .generation = session->generation,
                .db = info.level_mdb / 1000.0f,
                .event = info.event,
                .loud = info.loud,
                .event_error =
                    info.observation == XIAOTAI_ERR_NOT_SUPPORTED ? -ENOTSUP : (info.observation ? -EIO : 0),
                .playing = atomic_load(&s->playing) || atomic_load(&s->rx.samples) ||
                           (int32_t)(tick() - atomic_load(&s->dac_tail_ms)) < 0};
            xt_listener_observe(&observation);
            continue;
        }
        if (!(gate & SEND)) continue;
        AudioBlock *block = audio_reserve(&s->tx, PCM_COUNT);
        if (!block) continue;
        if (gate & PRIVATE) memset(pcm, 0, sizeof(pcm));
        if (s->encoder) {
            int len = opus_encode(s->encoder, pcm, PCM_COUNT, block->data, AUDIO_MAX);
            if (len < 0) {
                stream_fail(s, -EIO);
                break;
            }
            block->size = (unsigned)len;
            block->format = OPUS;
        } else if (session->formats.up == XIAOTAI_AUDIO_UP_ALAW_16K) {
            xiaotai_media_alaw_encode(pcm, PCM_COUNT, block->data);
            block->size = PCM_COUNT;
            block->format = ALAW;
        } else {
            size_t n = xiaotai_media_down2_process(&down, pcm, PCM_COUNT, reduced, PCM_COUNT / 2);
            if (n != PCM_COUNT / 2) {
                stream_fail(s, -EIO);
                break;
            }
            xiaotai_media_alaw_encode(reduced, n, block->data);
            block->size = n;
            block->format = PCMA;
        }
        block->stamp = (uint32_t)(pts / 1000);
        block->ticket = gate;
        audio_publish(&s->tx, block);
    }
    memset(pcm, 0, sizeof(pcm));
}

static int decode(Stream *s, xiaotai_media_up2_t *up, const AudioBlock *b, int16_t *pcm)
{
    if (b->format == OPUS)
        return opus_decode(s->decoder, b->data, b->size, pcm, XIAOTAI_OPUS_16K_PACKET_MAX_SAMPLES, 0);
    int16_t narrow[XIAOTAI_PCMA_DOWN_MAX];
    xiaotai_media_alaw_decode(b->data, b->size, narrow);
    if (!up->initialized) xiaotai_media_up2_reset(up, narrow[0]);
    return (int)xiaotai_media_up2_process(up, narrow, b->size, pcm, XIAOTAI_OPUS_16K_PACKET_MAX_SAMPLES);
}

/* Only this worker writes the device. A flush waits for a new decoder
 * epoch, never for old samples to play. An input can hold at most one loan. */
static bool apply_gain(Stream *io, unsigned *current)
{
    const xiaotai_audio_output_t *p = io->owner->speaker;
    unsigned wanted = stream_gain(io);
    if (!p || *current == wanted) return true;
    if ((!wanted && (p->set_muted(p->self, true) || xiaotai_hal_audio_discard(p))) ||
        p->set_volume(p->self, (uint8_t)wanted) ||
        (wanted && (!*current || *current == UINT32_MAX) && p->set_muted(p->self, false))) {
        stream_fail(io, -EIO);
        return false;
    }
    *current = wanted;
    return true;
}

static void drop(Stream *io, bool failed_write)
{
    media_lock();
    if (failed_write) media_add(&io->owner->diag.playback_write_errors, 1);
    media_add(&io->owner->diag.audio_drops, 1);
    media_unlock();
}

static bool send_block(Stream *io, const int16_t *samples, unsigned count, unsigned timeout, unsigned *errors,
                       bool filler)
{
    const xiaotai_audio_output_t *p = io->owner->speaker;
    int16_t out[PCM_COUNT] = {0};
    if (samples) memcpy(out, samples, count * sizeof(*out));
    bool mixed = xt_mix_block(&io->owner->mix, out, count);
    if (!stream_gain(io)) memset(out, 0, count * sizeof(*out));
    xiaotai_err_t err = xiaotai_hal_audio_write_timed(p, out, count * sizeof(*out), timeout);
    if (mixed) xt_mix_done(&io->owner->mix, !err);
    if (err) {
        if (filler) {
            media_lock();
            media_add(&io->owner->diag.playback_write_errors, 1);
            media_unlock();
        } else
            drop(io, true);
        if (++*errors >= 8) stream_fail(io, -EIO);
        return false;
    }
    if (samples) media_playback_written(io->owner, out, count);
    *errors = 0;
    return true;
}

void xt_pcm_playback(void *ctx)
{
    Stream *s = ctx;
    media_session_t *owner = s->owner;
    const bool burst = owner->policy == XIAOTAI_PLAYBACK_BURST;
    const bool continuous = owner->policy == XIAOTAI_PLAYBACK_CONTINUOUS;
    xiaotai_media_up2_t up = {0};
    xiaotai_audio_buffer_t gate;
    xiaotai_audio_pause_t pause = {0};
    unsigned playback_turn = 0, turn = 0, volume = UINT32_MAX, errors = 0;
    unsigned limit = owner->speaker ? owner->speaker->info.max_write_frames : PCM_COUNT;
    if (!limit || limit > PCM_COUNT) limit = PCM_COUNT;
    int16_t pcm[XIAOTAI_OPUS_16K_PACKET_MAX_SAMPLES];
    uint32_t tail = tick(), next_fill = tail;
    AudioBlock *b = NULL;
    xiaotai_audio_buffer_reset(&gate);
    while (!atomic_load(&s->stopped)) {
        if (!apply_gain(s, &volume)) break;
        unsigned round = atomic_load(&s->round);
        if (round != atomic_load(&s->applied)) {
            if (b) audio_release(&s->rx, b);
            while ((b = audio_take(&s->rx))) audio_release(&s->rx, b);
            if (owner->speaker && xiaotai_hal_audio_discard(owner->speaker)) {
                stream_fail(s, -EIO);
                break;
            }
            if (s->decoder) (void)opus_decoder_ctl(s->decoder, OPUS_RESET_STATE);
            up = (xiaotai_media_up2_t){0};
            xiaotai_audio_buffer_reset(&gate);
            xiaotai_audio_pause_reset(&pause);
            tail = next_fill = tick();
            s->priming = continuous;
            atomic_store(&s->dac_tail_ms, tail);
            media_lock();
            owner->playback_started = false;
            atomic_store(&s->applied, round);
            media_wake(MEDIA_CONTROL);
            media_unlock();
        }
        if (!b) b = audio_take(&s->rx);
        uint32_t now = tick();
        if (atomic_load(&s->round) != round) continue;
        if (b && b->ticket != round) {
            audio_release(&s->rx, b);
            b = NULL;
            continue;
        }
        if (b && !burst && !continuous && xiaotai_media_expired(now, b->stamp, XIAOTAI_LIVE_RX_MS)) {
            drop(s, false);
            audio_release(&s->rx, b);
            b = NULL;
            continue;
        }
        bool ended = atomic_load(&s->round_ended);
        unsigned queued = (atomic_load(&s->rx.samples) + 15u) / 16u;
        if (s->priming && b && (queued >= 320 || now - b->stamp >= 320 || ended)) s->priming = false;
        bool ready = b && !s->priming;
        if (burst) {
            unsigned before = gate.underruns;
            bool release = xiaotai_audio_buffer_ready(&gate, now, queued, b ? b->stamp : 0, tail, ended,
                                                      queued >= s->rx.limit / 16u ||
                                                          audio_pending(&s->rx) + 1 >= s->rx.slots);
            owner->playback_underruns += gate.underruns - before;
            ready = ready && release;
        }
        if (!ready) {
            media_lock();
            bool fill = owner->speaker && (owner->mix.mixing || (continuous && !s->priming && !ended));
            media_unlock();
            if (fill && !atomic_load(&s->draining) && (int32_t)(now - next_fill) >= 0) {
                (void)send_block(s, NULL, limit, 100, &errors, true);
                next_fill = now + (limit + 15) / 16;
            } else
                (void)xiaotai_signal_take(&s->rx_work, fill ? 2 : (b ? 8 : 20));
            continue;
        }
        atomic_store(&s->playing, true);
        /* A PCMA fragment interrupts the Opus predictive history and vice
         * versa. Preserve the shared queue, timestamps and DAC tail. */
        if (b->format == OPUS && up.initialized) {
            up = (xiaotai_media_up2_t){0};
            /* The intervening PCMA samples already filled that interval. */
            xiaotai_audio_pause_reset(&pause);
            (void)opus_decoder_ctl(s->decoder, OPUS_RESET_STATE);
        }
        int n = decode(s, &up, b, pcm);
        unsigned samples = n > 0 && (unsigned)n == b->samples ? (unsigned)n : 0;
        if (!samples)
            drop(s, false);
        else {
            media_lock();
            measure(&owner->decoded_energy, &owner->diag.decoded_samples, &owner->diag.decoded_rms, pcm, samples);
            media_unlock();
        }
        /* Packet timestamps are sender time. Only packet Opus has omitted
         * pauses. Expiry and the hardware tail use local monotonic time. */
        unsigned quiet = 0;
        if (burst && playback_turn != b->turn) {
            owner->playback_started = false;
            playback_turn = b->turn;
        }
        if (burst && volume && samples && b->format == OPUS) {
            if (turn != b->turn) {
                xiaotai_audio_pause_reset(&pause);
                turn = b->turn;
            }
            quiet = 16u * xiaotai_audio_pause_plan(&pause, b->media_ms, 1, b->samples, 0);
        }
        for (unsigned at = 0; owner->speaker && (quiet || at < samples);) {
            if (round != atomic_load(&s->round) || atomic_load(&s->stopped)) break;
            if (!apply_gain(s, &volume)) break;
            unsigned age = tick() - b->stamp;
            unsigned timeout = (burst || continuous)       ? 100
                               : age >= XIAOTAI_LIVE_RX_MS ? 0
                                                           : XIAOTAI_LIVE_RX_MS - age;
            if (!timeout) {
                drop(s, false);
                break;
            }
            unsigned remaining = quiet ? quiet : samples - at;
            unsigned take = remaining < limit ? remaining : limit;
            if (!send_block(s, quiet ? NULL : pcm + at, take, timeout, &errors, false)) {
                xiaotai_audio_pause_reset(&pause);
                break;
            }
            if (quiet)
                quiet -= take;
            else
                at += take;
            now = tick();
            uint32_t duration = (take + 15u) / 16u;
            if ((int32_t)(now - tail) > 0) tail = now;
            tail += duration;
            next_fill = tail;
            atomic_store(&s->dac_tail_ms, tail);
            if (burst) xiaotai_audio_buffer_written(&gate, duration, now);
        }
        audio_release(&s->rx, b);
        b = NULL;
        atomic_store(&s->playing, false);
        if (atomic_load(&s->draining)) media_wake(MEDIA_CONTROL);
    }
    if (b) audio_release(&s->rx, b);
    if (burst) owner->playback_overflows = atomic_load(&s->rx.rejected);
    memset(pcm, 0, sizeof(pcm));
}
