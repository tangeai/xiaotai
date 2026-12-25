// SPDX-License-Identifier: MIT
#include "stream_internal.h"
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
    _Static_assert(PCM_COUNT == 16000 / 50, "One 20 ms mono Opus packet per capture period");
    int16_t pcm[PCM_COUNT], reduced[PCM_COUNT / 2];
    xiaotai_media_down2_t down = {0};
    unsigned previous = UINT32_MAX, sequence = 0;
    int64_t floor = xiaotai_time_us(), last = floor;
    while (!atomic_load(&s->stopped)) {
        unsigned gate = atomic_load(&s->audio_gate);
        if (gate != previous) {
            previous = gate;
            floor = xiaotai_time_us();
            reset_input(s, &down);
        }
        size_t bytes = 0;
        int rc = s->mic->read(s->mic->self, pcm, sizeof(pcm), &bytes);
        if (atomic_load(&s->stopped)) break;
        int64_t now = xiaotai_time_us();
        if (rc || bytes != sizeof(pcm)) {
            if (now - last >= 2000000) { stream_fail(s, -ETIMEDOUT); break; }
            if (rc != XIAOTAI_ERR_TIMEOUT) xiaotai_delay_ms(2);
            ++sequence;
            continue;
        }
        xt_capture_info_t info;
        xt_hal_av_capture_info(&info);
        ++sequence;
        int64_t pts = (int64_t)info.pts_us;
        if (now - pts > 250000 || pts > now + 50000 || pts < floor) {
            if (now - last >= 2000000) { stream_fail(s, -ESTALE); break; }
            continue;
        }
        last = now;
        if (gate != atomic_load(&s->audio_gate)) continue;
        if (s->cfg.observe) {
            const xt_pcm_observation_t observation = {
                .pcm = pcm, .pts_us = info.pts_us, .sequence = sequence, .generation = s->cfg.generation,
                .db = info.level_db, .event = info.event, .loud = info.loud,
                .event_error = info.event_error,
                .playing = atomic_load(&s->playing) || atomic_load(&s->rx.samples) ||
                           (int32_t)(tick() - atomic_load(&s->dac_tail_ms)) < 0
            };
            s->cfg.observe(&observation);
            continue;
        }
        if (!(gate & SEND)) continue;
        AudioBlock *block = audio_reserve(&s->tx, PCM_COUNT);
        if (!block) continue;
        if (gate & PRIVATE) memset(pcm, 0, sizeof(pcm));
        if (s->encoder) {
            int len = opus_encode(s->encoder, pcm, PCM_COUNT, block->data, AUDIO_MAX);
            if (len < 0) { stream_fail(s, -EIO); break; }
            block->size = (unsigned)len;
            block->format = OPUS;
        } else {
            size_t n = xiaotai_media_down2_process(&down, pcm, PCM_COUNT, reduced, PCM_COUNT / 2);
            if (n != PCM_COUNT / 2) { stream_fail(s, -EIO); break; }
            xiaotai_media_alaw_encode(reduced, n, block->data);
            block->size = n;
            block->format = PCMA;
        }
        block->stamp = (uint32_t)(pts / 1000);
        block->ticket = gate;
        if (!audio_publish(&s->tx, block)) { stream_fail(s, -EIO); break; }
    }
    memset(pcm, 0, sizeof(pcm));
}

static int decode(Stream *s, xiaotai_media_up2_t *up, const AudioBlock *b, int16_t *pcm)
{
    if (b->format == OPUS) return opus_decode(s->decoder, b->data, b->size, pcm, 1920, 0);
    if (b->format == RAW) {
        memcpy(pcm, b->data, b->size);
        return b->samples;
    }
    int16_t narrow[960];
    xiaotai_media_alaw_decode(b->data, b->size, narrow);
    if (!up->initialized) xiaotai_media_up2_reset(up, narrow[0]);
    return (int)xiaotai_media_up2_process(up, narrow, b->size, pcm, 1920);
}

void xt_pcm_playback(void *ctx)
{
    Stream *s = ctx;
    xiaotai_media_up2_t up = {0};
    xiaotai_audio_buffer_t gate;
    xiaotai_audio_pause_t pause = {0};
    int16_t silence[PCM_COUNT] = {0};
    unsigned turn = 0;
    int16_t pcm[1920];
    unsigned volume = UINT32_MAX, errors = 0;
    uint32_t tail = tick();
    AudioBlock *b = NULL;
    xiaotai_audio_buffer_reset(&gate);
    while (!atomic_load(&s->stopped)) {
        unsigned wanted = atomic_load(&s->volume);
        if (wanted != volume) {
            /* Clear queued audio on entry to mute. The worker owns all output
             * operations, so a gain change never races an output write. */
            if ((!wanted && s->speaker->set_muted(s->speaker->self,true)) ||
                s->speaker->set_volume(s->speaker->self,(uint8_t)wanted) ||
                (wanted && (!volume || volume==UINT32_MAX) && s->speaker->set_muted(s->speaker->self,false))) {
                stream_fail(s, -EIO);
                break;
            }
            if (!wanted || !volume) xiaotai_audio_pause_reset(&pause);
            volume = wanted;
        }
        unsigned round = atomic_load(&s->round);
        if (round != atomic_load(&s->applied)) {
            xt_hal_av_flush();
            (void)opus_decoder_ctl(s->decoder, OPUS_RESET_STATE);
            up = (xiaotai_media_up2_t){0};
            xiaotai_audio_buffer_begin_round(&gate);
            xiaotai_audio_pause_reset(&pause);
            tail = tick();
            atomic_store(&s->dac_tail_ms, tail);
            atomic_store(&s->applied, round);
        }
        if (!b) b = audio_take(&s->rx);
        uint32_t now = tick();
        if (!b) {
            if (s->cfg.buffered)
                (void)xiaotai_audio_buffer_ready(&gate, now, 0, 0, tail,
                                                atomic_load(&s->round_ended), false);
            (void)xiaotai_signal_take(&s->rx_work, 20);
            continue;
        }
        /* The producer may have started a new round between the snapshot
         * and dequeue. Keep the loan until the decoder advances as well. */
        if (atomic_load(&s->round) != round) continue;
        if (b->ticket != round || (!s->cfg.buffered &&
            xiaotai_media_expired(now, b->stamp, XIAOTAI_LIVE_RX_MS))) {
            audio_release(&s->rx, b);
            b = NULL;
            continue;
        }
        unsigned queued = (atomic_load(&s->rx.samples) + 15u) / 16u;
        if (s->cfg.buffered && !xiaotai_audio_buffer_ready(&gate, now, queued, b->stamp, tail,
                atomic_load(&s->round_ended), queued >= PLAYOUT_MS ||
                xiaotai_queue_count(&s->rx.pending) + 1 >= XIAOTAI_AI_PACKET_CAPACITY)) {
            (void)xiaotai_signal_take(&s->rx_work, 8);
            continue;
        }
        atomic_store(&s->playing, true);
        int count = decode(s, &up, b, pcm);
        /* Match the 20 ms capture period even for a multi-frame Opus packet.
         * Never replay a failed device write. Its progress is unknown. */
        unsigned limit = s->speaker->info.max_write_frames;
        if (!limit || limit > PCM_COUNT) limit = PCM_COUNT;
        unsigned samples = count > 0 && count <= 1920 ? (unsigned)count : 0;
        /* Only AI omits silence on the wire. Keep its media clock separate
         * from arrival, expiry and buffering. Pace silence in normal device
         * periods so that mute, cut and teardown remain interruptible. */
        unsigned quiet = 0;
        if (s->cfg.buffered && volume && samples && b->format == OPUS) {
            if (turn != b->turn) {
                xiaotai_audio_pause_reset(&pause);
                turn = b->turn;
            }
            quiet = 16u * xiaotai_audio_pause_plan(&pause, b->media_ms, 1, b->samples, 0);
        }
        for (unsigned at = 0; quiet || at < samples;) {
            if (round != atomic_load(&s->round) || atomic_load(&s->stopped) ||
                (volume && !atomic_load(&s->volume))) break;
            uint32_t age = tick() - b->stamp;
            unsigned timeout = s->cfg.buffered ? 100 : age >= XIAOTAI_LIVE_RX_MS ? 0 : XIAOTAI_LIVE_RX_MS - age;
            if (!timeout) break;
            unsigned remaining = quiet ? quiet : samples - at;
            unsigned take = remaining < limit ? remaining : limit;
            xt_hal_av_output_mode(s->cfg.boost, timeout);
            if (s->speaker->write(s->speaker->self, quiet ? silence : pcm + at, take * sizeof(*pcm))) {
                xiaotai_audio_pause_reset(&pause);
                if (++errors >= 8) stream_fail(s, -EIO);
                break;
            }
            if (quiet) quiet -= take;
            else at += take;
            errors = 0;
            now = tick();
            uint32_t duration = (take + 15u) / 16u;
            if ((int32_t)(now - tail) > 0) tail = now;
            tail += duration;
            atomic_store(&s->dac_tail_ms, tail);
            if (s->cfg.buffered) xiaotai_audio_buffer_written(&gate, duration, now);
        }
        audio_release(&s->rx, b);
        b = NULL;
        atomic_store(&s->playing, false);
    }
    if (b) audio_release(&s->rx, b);
    memset(pcm, 0, sizeof(pcm));
}
