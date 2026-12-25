// SPDX-License-Identifier: MIT
/* Admission is serialized on the framework owner. Opening a device, joining a
 * worker and restoring the previous device owner never block that task. */
#include "stream_internal.h"
#include "xiaotai/media_frame.h"
#include "frame_input.h"

static Stream s;

enum { TX_AUDIO = 1, TX_VIDEO = 2, RX_AUDIO = 4, ACCEPTING = 8 };

/* Never keep a payload across a generation change. Only the controller
 * drains outstanding loans, off the business and callback tasks. */
static int enter_lane(uint64_t generation, unsigned lane)
{
    unsigned lanes = atomic_load(&s.lanes);
    for (;;) {
        if (!(lanes & ACCEPTING)) return -ESTALE;
        if (lanes & lane) return -EAGAIN;
        if (atomic_compare_exchange_weak(&s.lanes, &lanes, lanes | lane)) break;
    }
    int rc = -ESTALE;
    if (s.cfg.generation == generation && !s.cfg.observe && !atomic_load(&s.stopped)) {
        unsigned phase = atomic_load(&s.phase);
        if (phase == XT_STREAM_READY) return 0;
        /* A current AI downlink may retry after the device finishes opening.
         * Never accept a packet early or retry a retired generation. */
        if (phase == XT_STREAM_STARTING && lane == RX_AUDIO && s.cfg.opus && s.cfg.buffered)
            rc = -EAGAIN;
    }
    atomic_fetch_and(&s.lanes, ~lane);
    return rc;
}

static int open_stream(void)
{
    const xt_stream_config_t *cfg = &s.cfg;
    if (!s.mic || !s.speaker) return -ENODEV;
    int err = 0;
    if (cfg->opus) {
        s.encoder = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &err);
        if (!s.encoder) return -ENOMEM;
        if (opus_encoder_ctl(s.encoder, OPUS_SET_BITRATE(24000)) ||
            opus_encoder_ctl(s.encoder, OPUS_SET_COMPLEXITY(3)) ||
            opus_encoder_ctl(s.encoder, OPUS_SET_DTX(0))) return -EINVAL;
    }
    s.decoder = opus_decoder_create(16000, 1, &err);
    if (!s.decoder) return -ENOMEM;
    if (s.mic->open(s.mic->self)) return -EBUSY;
    s.mic_open = true;
    if (s.speaker->open(s.speaker->self)) return -EBUSY;
    s.speaker_open = true;
    if (s.speaker->set_volume(s.speaker->self, (uint8_t)atomic_load(&s.volume)) ||
        s.speaker->set_muted(s.speaker->self, !atomic_load(&s.volume)) ||
        s.speaker->set_enabled(s.speaker->self, true)) return -EIO;
    xt_hal_av_detect(cfg->observe != NULL);
    if (xt_worker_start(&s.playback, xt_pcm_playback, &s, 256u*1024u, XT_WORKER_HIGHEST) ||
        xt_worker_start(&s.capture, xt_pcm_capture, &s, 256u*1024u, XT_WORKER_HIGHEST) ||
        (s.camera && !cfg->observe &&
         xt_worker_start(&s.video, xt_h264_capture, &s, 256u*1024u, XT_WORKER_HIGH))) return -ENOMEM;
    return 0;
}

/* Preserve the first failure through IDLE. The integrated driver releases
 * PCM before returning an OEM restore error. A borrowed buffer is different:
 * keep ownership and retry after the outstanding return, off the owner task. */
static bool close_channel(xiaotai_err_t result)
{
    if (!result) return false;
    int expected = 0;
    atomic_compare_exchange_strong(&s.error, &expected,
        result == XIAOTAI_ERR_TIMEOUT ? -ETIMEDOUT : -EIO);
    return result == XIAOTAI_ERR_BUSY;
}

static void release_stream(void)
{
    atomic_store(&s.stopped, true);
    atomic_fetch_and(&s.lanes, ~ACCEPTING);
    while (atomic_load(&s.lanes)) xiaotai_delay_ms(1);
    xiaotai_signal_give(&s.rx_work);
    xt_worker_join(&s.video);
    xt_worker_join(&s.capture);
    xt_worker_join(&s.playback);
    if (s.speaker_open) s.speaker_open = close_channel(s.speaker->close(s.speaker->self));
    if (s.mic_open) s.mic_open = close_channel(s.mic->close(s.mic->self));
    if (s.decoder) opus_decoder_destroy(s.decoder);
    if (s.encoder) opus_encoder_destroy(s.encoder);
    s.encoder = NULL;
    s.decoder = NULL;
}

static void controller(void *unused)
{
    (void)unused;
    for (;;) {
        (void)xiaotai_signal_take(&s.work, 200);
        unsigned state = atomic_load(&s.phase);
        if (state == XT_STREAM_IDLE || state == XT_STREAM_FAILED) {
            if (atomic_load(&s.quit)) break;
            continue;
        }
        /* A failed open may still be waiting for a borrowed slot to
         * return. Only retry close during that window, never reopen. */
        if (state == XT_STREAM_STARTING && !atomic_load(&s.stopped)) {
            int rc = open_stream();
            if (rc) stream_fail(&s, rc);
            unsigned expected = XT_STREAM_STARTING;
            if (!atomic_load(&s.stopped))
                atomic_compare_exchange_strong(&s.phase, &expected, XT_STREAM_READY);
        }
        if (atomic_load(&s.stopped) || atomic_load(&s.quit) ||
            atomic_load(&s.phase) == XT_STREAM_STOPPING) {
            release_stream();
            if (s.speaker_open || s.mic_open) {
                if (atomic_load(&s.quit)) break;
                continue;
            }
            unsigned expected = atomic_load(&s.phase);
            /* STOPPING acknowledges errors during an intentional stop. */
            for (;;) {
                int result = atomic_load(&s.error) && expected != XT_STREAM_STOPPING ?
                             XT_STREAM_FAILED : XT_STREAM_IDLE;
                if (atomic_compare_exchange_weak(&s.phase, &expected, (unsigned)result)) break;
            }
        }
        if (atomic_load(&s.quit)) break;
    }
}

int xt_stream_init(void)
{
    if (s.controller) return -EALREADY;
    s.mic = xiaotai_hal_audio_input(0);
    s.speaker = xiaotai_hal_audio_output(0);
    s.camera = xiaotai_hal_camera(0);
    if (!s.mic || !s.speaker) return -ENODEV;
    if (s.camera) {
        s.picture = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, VIDEO_MAX);
        if (!s.picture) return -ENOMEM;
    }
    if (!audio_queue_init(&s.tx, s.audio_tx, XIAOTAI_UPLINK_SLOTS)) goto memory;
    if (!audio_queue_init(&s.rx, s.audio_rx, XIAOTAI_AI_PACKET_CAPACITY)) goto tx;
    if (xiaotai_signal_init(&s.work)) goto rx;
    if (xiaotai_signal_init(&s.rx_work)) goto work;
    atomic_store(&s.phase, XT_STREAM_IDLE);
    atomic_store(&s.quit, false);
    if (!xt_worker_start(&s.controller, controller, NULL, 512u*1024u, XT_WORKER_NORMAL)) return 0;
    xiaotai_signal_deinit(&s.rx_work);
work:
    xiaotai_signal_deinit(&s.work);
rx:
    audio_queue_deinit(&s.rx);
tx:
    audio_queue_deinit(&s.tx);
memory:
    xiaotai_mem_free(s.picture);
    s.picture = NULL;
    return -ENOMEM;
}

void xt_stream_shutdown(void)
{
    if (!s.controller) return;
    atomic_store(&s.quit, true);
    atomic_store(&s.stopped, true);
    xiaotai_signal_give(&s.work);
    xt_worker_join(&s.controller);
    audio_queue_deinit(&s.rx);
    audio_queue_deinit(&s.tx);
    xiaotai_signal_deinit(&s.work);
    xiaotai_signal_deinit(&s.rx_work);
    xiaotai_mem_free(s.picture);
    s.picture = NULL;
    memset(s.audio_tx, 0, sizeof(s.audio_tx));
    memset(s.audio_rx, 0, sizeof(s.audio_rx));
    atomic_store(&s.phase, XT_STREAM_IDLE);
}

int xt_stream_begin(const xt_stream_config_t *cfg)
{
    if (!cfg || !cfg->generation || cfg->volume < 0 || cfg->volume > 100 ||
        (cfg->camera && !s.camera) || (cfg->observe && (cfg->send_audio || cfg->camera))) return -EINVAL;
    if (!s.controller || atomic_load(&s.phase) != XT_STREAM_IDLE) return -EBUSY;
    s.cfg = *cfg;
    s.need_key = true;
    atomic_store(&s.volume, cfg->volume);
    atomic_store(&s.stopped, false);
    atomic_store(&s.error, 0);
    atomic_store(&s.key, true);
    atomic_store(&s.audio_gate, cfg->send_audio ? SEND : 0);
    atomic_store(&s.camera_off_ack, ~0u);
    atomic_store(&s.video_gate, cfg->camera ? SEND : 0);
    if (!audio_queue_reset(&s.tx, XIAOTAI_UPLINK_SLOTS, XIAOTAI_UPLINK_SLOTS * PCM_COUNT, false) ||
        !audio_queue_reset(&s.rx, cfg->buffered ? XIAOTAI_AI_PACKET_CAPACITY : XIAOTAI_LIVE_RX_SLOTS,
                           (cfg->buffered ? PLAYOUT_MS : XIAOTAI_LIVE_RX_MS) * 16u, cfg->buffered))
        return -EIO;
    atomic_store(&s.video_ready, false);
    atomic_store(&s.applied, 1);
    atomic_store(&s.round, 1);
    atomic_store(&s.turn, 0);
    atomic_store(&s.admitted, 1);
    atomic_store(&s.round_ended, false);
    atomic_store(&s.dac_tail_ms, tick());
    atomic_store(&s.playing, false);
    atomic_store(&s.lanes, ACCEPTING);
    atomic_store(&s.phase, XT_STREAM_STARTING);
    xiaotai_signal_give(&s.work);
    return 0;
}

xt_stream_phase_t xt_stream_phase(void) { return (xt_stream_phase_t)atomic_load(&s.phase); }
int xt_stream_error(void) { return atomic_load(&s.error); }

void xt_stream_end(uint32_t generation)
{
    if (!s.controller || s.cfg.generation != generation) return;
    unsigned phase = atomic_load(&s.phase);
    for (;;) {
        if (phase == XT_STREAM_IDLE || phase == XT_STREAM_STOPPING) return;
        unsigned next = phase == XT_STREAM_FAILED ? XT_STREAM_IDLE : XT_STREAM_STOPPING;
        if (atomic_compare_exchange_weak(&s.phase, &phase, next)) {
            if (next == XT_STREAM_STOPPING) {
                atomic_store(&s.stopped, true);
                xiaotai_signal_give(&s.work);
            }
            return;
        }
    }
}

static bool current(uint32_t generation)
{
    unsigned p = atomic_load(&s.phase);
    return (p == XT_STREAM_READY || p == XT_STREAM_STARTING) && s.cfg.generation == generation;
}

static void gate(atomic_uint *state, unsigned bit, bool on)
{
    unsigned v = atomic_load(state);
    if (((v & bit) != 0) != on) atomic_store(state, (v ^ bit) + REVISION);
}

void xt_stream_publish(uint32_t generation, bool audio, bool video)
{
    if (!current(generation) || s.cfg.observe) return;
    gate(&s.audio_gate, SEND, audio);
    gate(&s.video_gate, SEND, video);
}

bool xt_stream_camera_idle(uint32_t generation)
{
    if (!current(generation)) return false;
    unsigned gate=atomic_load(&s.video_gate);
    return !(gate & SEND) && (!s.camera || s.cfg.observe || atomic_load(&s.camera_off_ack)==gate);
}

void xt_stream_volume(int percent)
{
    if (percent >= 0 && percent <= 100) atomic_store(&s.volume, (unsigned)percent);
}

void xt_stream_key(uint32_t generation)
{
    if (current(generation)) atomic_store(&s.key, true);
}

int xt_stream_privacy(uint32_t generation, bool mic, bool camera)
{
    if (!current(generation)) return -ESTALE;
    gate(&s.audio_gate, PRIVATE, mic);
    gate(&s.video_gate, PRIVATE, camera);
    return 0;
}

static bool peek_packet(bool video, xt_stream_packet_t *out)
{
    if (!out || xt_stream_phase() != XT_STREAM_READY) return false;
    if (video) {
        if (!atomic_load(&s.video_ready)) return false;
        if (s.video_ticket != atomic_load(&s.video_gate) ||
            xiaotai_media_expired(tick(), s.image.timestamp_ms, 500)) {
            atomic_store(&s.video_ready, false);
            atomic_store(&s.key, true);
            s.need_key = true;
            return false;
        }
        *out = s.image;
        return true;
    }
    for (unsigned n = 0; n < XIAOTAI_UPLINK_SLOTS; ++n) {
        AudioBlock *block = audio_take(&s.tx);
        if (!block) break;
        if (block->ticket == atomic_load(&s.audio_gate) &&
            !xiaotai_media_expired(tick(), block->stamp, XIAOTAI_UPLINK_MAX_AGE_MS)) {
            *out = (xt_stream_packet_t){.data = block->data, .size = block->size, .loan = block,
                .generation = s.cfg.generation, .timestamp_ms = block->stamp, .opus = block->format == OPUS};
            return true;
        }
        audio_release(&s.tx, block);
    }
    return false;
}

xiaotai_frame_result_t xiaotai_media_take(uint64_t generation, xiaotai_frame_kind_t kind,
                                          xiaotai_frame_sink_t sink)
{
    if (!generation || !sink || (kind != XIAOTAI_FRAME_AUDIO && kind != XIAOTAI_FRAME_VIDEO))
        return XIAOTAI_FRAME_INVALID;
    const bool video = kind == XIAOTAI_FRAME_VIDEO;
    const unsigned lane = video ? TX_VIDEO : TX_AUDIO;
    const int rc = enter_lane(generation, lane);
    if (rc) return rc == -EAGAIN ? XIAOTAI_FRAME_AGAIN : XIAOTAI_FRAME_INACTIVE;
    xiaotai_frame_result_t result = XIAOTAI_FRAME_AGAIN;
    xt_stream_packet_t packet;
    if (peek_packet(video, &packet)) {
        if (video && s.need_key && !packet.key) {
            atomic_store(&s.key, true);
        } else {
            const xiaotai_media_frame_t frame = {
                .format = video ? XIAOTAI_FRAME_H264 : packet.opus ? XIAOTAI_FRAME_OPUS_16K : XIAOTAI_FRAME_PCMA,
                .data = packet.data, .size = packet.size, .key = packet.key, .timestamp_ms = packet.timestamp_ms
            };
            result = sink(generation, &frame);
            if (video) {
                s.need_key = result != XIAOTAI_FRAME_OK;
                if (s.need_key) atomic_store(&s.key, true);
            }
        }
        if (video) atomic_store(&s.video_ready, false);
        else audio_release(&s.tx, packet.loan);
    }
    atomic_fetch_and(&s.lanes, ~lane);
    return result;
}

static int accept(uint32_t generation, unsigned format, uint32_t media_ms, const void *data, size_t len)
{
    if (!current(generation)) return -ESTALE;
    if (xt_stream_phase() != XT_STREAM_READY) return -EAGAIN;
    /* Capture before validation or queue work. The business owner closes
     * admission at interrupt, before the transport has consumed its job.
     * A racing submission can only publish a retired ticket. */
    const unsigned round = atomic_load(&s.round);
    const unsigned turn = atomic_load(&s.turn);
    if ((format == OPUS && !(s.cfg.opus || s.cfg.opus_downlink)) ||
        (format == PCMA && s.cfg.opus)) return -EINVAL;
    if (format == OPUS && s.cfg.buffered && round != atomic_load(&s.admitted)) return -EAGAIN;
    if (!data || !len || len > AUDIO_MAX || (format == PCMA && len > XIAOTAI_PCMA_DOWN_MAX)) return -EINVAL;
    int samples = format == OPUS ? opus_packet_get_nb_samples(data, (opus_int32)len, 16000) :
                  format == PCMA ? (int)len * 2 : (int)len / 2;
    if (samples <= 0 || samples > 1920) return -EINVAL;
    AudioBlock *block = audio_reserve(&s.rx, (unsigned)samples);
    if (!block) return -EAGAIN;
    block->ticket = round;
    block->format = format;
    block->stamp = tick();
    block->media_ms = media_ms;
    block->turn = turn;
    block->size = len;
    memcpy(block->data, data, len);
    if (!audio_publish(&s.rx, block)) return -EIO;
    xiaotai_signal_give(&s.rx_work);
    return 0;
}

int xt_ingest_audio(uint32_t generation, bool opus, uint32_t media_ms, const void *data, size_t size)
{
    int rc = enter_lane(generation, RX_AUDIO);
    if (rc) return rc;
    rc = accept(generation, opus ? OPUS : PCMA, media_ms, data, size);
    atomic_fetch_and(&s.lanes, ~RX_AUDIO);
    return rc;
}

int xt_stream_prompt(uint32_t generation, const int16_t *pcm, size_t n)
{
    if (!s.cfg.observe || n > PCM_COUNT) return -EINVAL;
    return accept(generation, RAW, 0, pcm, n*2);
}

void xt_stream_round_begin(uint32_t generation)
{
    if (!current(generation)) return;
    ++s.turn;
    atomic_store(&s.round_ended, false);
    atomic_store(&s.admitted, atomic_load(&s.round));
}

void xt_stream_round_end(uint32_t generation)
{
    if (!current(generation)) return;
    atomic_store(&s.round_ended, true);
    xiaotai_signal_give(&s.rx_work);
}

void xt_stream_interrupt(uint32_t generation)
{
    if (!current(generation)) return;
    atomic_store(&s.round_ended, false);
    ++s.round;
    xiaotai_signal_give(&s.rx_work);
}

bool xt_stream_drained(uint32_t generation)
{
    return current(generation) && atomic_load(&s.applied) == atomic_load(&s.round) &&
           !atomic_load(&s.rx.samples) && !atomic_load(&s.playing) &&
           (int32_t)(tick() - atomic_load(&s.dac_tail_ms)) >= 0;
}
