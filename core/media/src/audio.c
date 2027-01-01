// SPDX-License-Identifier: MIT
#include "pipeline.h"
#ifdef XT_DEVICE_WAKE
#include "../sense/local.h"
#include "../sense/capture.h"
_Static_assert(XIAOTAI_MEDIA_BOARD_FRAME == SENSE_PCM_SAMPLES, "local PCM frame length mismatch");
#include "../stream/observation.h"
#endif
#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"
#include <stdio.h>
#include <string.h>

/* Device 0 is immutable for the boot. Only the serialized controller
 * opens devices. A failed rollback in one direction never poisons the other. */
static bool input_terminal;
static const xiaotai_audio_output_t *pending;

xiaotai_err_t xt_output_close(const xiaotai_audio_output_t *p)
{
    xiaotai_err_t err = p->close(p->self);
    if (err == XIAOTAI_ERR_BUSY) pending = p;
    return err;
}

xiaotai_media_status_t xt_pending_close(void)
{
    if (xt_output_terminal()) return XIAOTAI_MEDIA_IO;
    if (!pending) return XIAOTAI_MEDIA_OK;
    xiaotai_err_t err = pending->close(pending->self);
    if (err == XIAOTAI_ERR_BUSY) return XIAOTAI_MEDIA_BUSY;
    pending = NULL;
    return err ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK;
}

/* Tracks an attempted set_enabled(true) whose physical state may be uncertain
 * even when set_enabled(true) fails, so rollback always confirms shutdown. */
static bool output_enable_attempted;

typedef enum {
    CLEANUP_OUTPUT_DISABLE = 0,
    CLEANUP_OUTPUT_CLOSE,
    CLEANUP_INPUT_CLOSE,
    CLEANUP_AEC_CLOSE,
    CLEANUP_KIND_COUNT
} cleanup_kind_t;

static const char *const cleanup_names[CLEANUP_KIND_COUNT] = {
    [CLEANUP_OUTPUT_DISABLE] = "output_disable",
    [CLEANUP_OUTPUT_CLOSE] = "output_close",
    [CLEANUP_INPUT_CLOSE] = "input_close",
    [CLEANUP_AEC_CLOSE] = "aec_close",
};
static uint64_t cleanup_errors[CLEANUP_KIND_COUNT];

static void record_cleanup_error(media_session_t *s, cleanup_kind_t kind, xiaotai_err_t err)
{
    media_lock();
    media_add(&cleanup_errors[kind], 1);
    uint64_t count = cleanup_errors[kind];
    media_unlock();
    const char *stage = cleanup_names[kind];
    XIAOTAI_LOGW("media", "gen=%lu cleanup %s failed: err=0x%x (count=%lu)", (unsigned long)s->generation, stage,
                 (unsigned)err, (unsigned long)count);
    xiaotai_args_t args = {.value = (int32_t)err};
    snprintf(args.text, sizeof args.text, "%s", stage);
    const uint64_t data[] = {s->generation, count};
    (void)xiaotai_event_emit("media.cleanup_error", &args, data, sizeof data);
}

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
    if (err == XIAOTAI_ERR_NOT_SUPPORTED) {
        XIAOTAI_LOGW("media", "gen=%lu reference channel present but AEC backend unavailable; "
                              "passing through raw mic frames (possible full-duplex echo)",
                     (unsigned long)s->generation);
        return XIAOTAI_MEDIA_OK;
    }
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
    if (err) {
        record_cleanup_error(s, CLEANUP_AEC_CLOSE, err);
        return false;
    }
    return true;
}
#endif

/* Only the input worker owns these buffers. Preserve AEC cadence and
 * priming, but never carry a partial mic block or pending output across a
 * privacy boundary. The decimator primes itself from the first new sample. */
static void capture_boundary(media_session_t *s, xiaotai_media_bridge_t *bridge)
{
    xiaotai_media_down2_reset(&bridge->down);
#if MEDIA_HAS_DEVICES
    media_aec_t *a = s->aec;
    if (a) {
        memset(a->samples, 0, a->filled * sizeof(int16_t));
        memset(a->samples + a->block, 0, a->filled * sizeof(int16_t));
        memset(a->samples + 2 * a->block, 0, a->ready * sizeof(int16_t));
    }
#else
    (void)s;
#endif
}

#if MEDIA_HAS_DEVICES
/* Incomplete samples cycle in steps of gcd(block, frame). Reserving
 * the largest residue (448 for 512/320) covers every later read. */
static size_t resume_lag(size_t block, size_t frame)
{
    size_t step = block;
    while (frame) {
        size_t next = step % frame;
        step = frame;
        frame = next;
    }
    return block - step;
}
#endif

/* Number of filter or mic samples, right-aligned in the transmitted frame. */
static size_t capture_pcm(media_session_t *s, unsigned epoch, bool resuming)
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
            xiaotai_err_t aec_err = xiaotai_hal_audio_aec_process(a->handle, mic, ref, clean + a->ready, a->block);
            if (aec_err) {
                /* History is undefined. Resume only with a fresh handle. */
                a->failed = true;
                XIAOTAI_LOGE("media", "gen=%lu aec process failed: err=0x%x; audio uplink halted",
                             (unsigned long)s->generation, (unsigned)aec_err);
                media_fault(s);
                break;
            }
            a->ready += a->block;
            a->filled = 0;
        }
        if (a->failed) {
            media_lock();
            if (s->phase == RUNNING && epoch == s->epoch) {
                media_add(&s->diag.audio_drops, pending + 1 + media_clear_capture_locked(s));
            }
            media_unlock();
            a->ready = a->filled = 0;
            return 0;
        }
        size_t count = frame;
        if (!a->primed && frame % a->block) {
            size_t total = a->ready + a->filled;
            if (resuming) {
                /* Earlier synthetic ticks already covered whole frames. */
                size_t lag = resume_lag(a->block, frame);
                if (total <= lag) return 0;
                count = total - lag;
            } else if (total < frame + a->block - 1) return 0;
        }
        a->primed = true;
        if (count < frame) memset(s->input, 0, (frame - count) * sizeof *clean);
        memcpy(s->input + frame - count, clean, count * sizeof *clean);
        a->ready -= count;
        memmove(clean, clean + count, a->ready * sizeof *clean);
        return count;
    }
#else
    (void)epoch;
    (void)resuming;
#endif
    for (size_t i = 0; i < frame; ++i) s->input[i] = s->input[i * channels + s->slot];
    return frame;
}

static bool pcm(const xiaotai_audio_desc_t *d)
{
    return d->encoding == XIAOTAI_AUDIO_PCM16 && d->rate_hz == XIAOTAI_MEDIA_BOARD_RATE && d->channels &&
           d->channels <= XIAOTAI_AUDIO_CHANNELS_MAX;
}

xiaotai_media_status_t media_audio_prepare(media_session_t *s)
{
    xiaotai_media_status_t prev = s->cfg.playback ? xt_pending_close() : XIAOTAI_MEDIA_OK;
    if (prev) return prev;
    if (s->cfg.capture && input_terminal) return XIAOTAI_MEDIA_IO;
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
    /* Freeze before any gate change. A call that later stops transmitting
     * must retain its original reopen policy, even with the same devices. */
    s->shared_ptt = s->policy == XIAOTAI_PLAYBACK_CONTINUOUS && s->cfg.capture && s->cfg.playback &&
                    !s->cfg.transmit && !s->cfg.video && !s->cfg.down_video &&
                    s->mic->info.group && s->mic->info.group == s->speaker->info.group;
    if (s->cfg.decode_audio) {
        const unsigned burst = xiaotai_mem_has_external() ? BURST_BYTES_EXTERNAL : BURST_BYTES_INTERNAL;
        s->capacity = s->policy == XIAOTAI_PLAYBACK_BURST        ? burst
                      : s->policy == XIAOTAI_PLAYBACK_CONTINUOUS ? PRIME_BYTES + XIAOTAI_PCMA_DOWN_MAX
                                                                 : PLAY_DEPTH * XIAOTAI_PCMA_DOWN_MAX;
        s->capacity += PACKET_CLOCK_WORDS * (s->capacity / XIAOTAI_MEDIA_NET_FRAME);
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
#include "audio_meter.h"

static uint16_t rms_u16(uint64_t sum_sq, uint32_t count)
{
    if (!count) return 0U;
    const uint64_t mean = sum_sq / count;
    uint32_t root = 0U;
    for (uint32_t bit = 32768U; bit; bit >>= 1) {
        const uint64_t cand = root + bit;
        if (cand * cand <= mean) root += bit;
    }
    return (uint16_t)root;
}

static uint32_t overruns(const xiaotai_audio_input_t *m)
{
    xiaotai_audio_stats_t stats = {0};
    if (m->stats) m->stats(m->self, &stats);
    return stats.overruns;
}

static void capture_backoff(media_session_t *s, unsigned epoch, xiaotai_err_t err, size_t got, size_t bytes,
                            unsigned consec_read_err, int64_t *next_log)
{
    const int64_t now_us = xiaotai_time_us();
    if (err != XIAOTAI_ERR_TIMEOUT) {
        if (now_us >= *next_log) {
            *next_log = now_us + 2000000LL;
            XIAOTAI_LOGE("media", "gen=%lu audio read failed: err=0x%x got=%u/%u consec=%u",
                         (unsigned long)s->generation, (unsigned)err, (unsigned)got, (unsigned)bytes,
                         consec_read_err);
        }
        media_fault(s);
    } else if (consec_read_err >= 10U && now_us >= *next_log) {
        *next_log = now_us + 2000000LL;
        XIAOTAI_LOGW("media", "gen=%lu audio read timeout: consec=%u",
                     (unsigned long)s->generation, consec_read_err);
    }
    media_lock();
    if (s->phase == RUNNING && !s->park_input && epoch == s->epoch) media_wait_locked(MEDIA_INPUT, 1);
    media_unlock();
}

static bool publish_capture_locked(media_session_t *s, const uint8_t *data, uint32_t stamp)
{
    media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_AUDIO];
    if (s->capture_count == s->capture_limit) {
        media_add(&s->diag.audio_drops, 1);
        if (s->shared_ptt) media_add(lane->busy ? &s->ptt.pinned : &s->ptt.replaced, 1);
        /* Keep the newest audio unless the oldest slot is still on loan. */
        if (lane->busy) return false;
        media_pop_capture_locked(s);
    }
    const unsigned tail = (s->capture_head + s->capture_count) % s->capture_limit;
    if (data) memcpy(s->capture_frames[tail].bytes, data, XIAOTAI_PCMA_UP_BYTES);
    else memset(s->capture_frames[tail].bytes, xiaotai_media_alaw_encode_sample(0), XIAOTAI_PCMA_UP_BYTES);
    s->capture_frames[tail].stamp = stamp;
    ++s->capture_count;
    lane->ready = true;
    return true;
}

/* Commit once, after all unlocked processing. A privacy change during
 * read, filtering or encoding invalidates the payload, never its clock.
 * Synthetic ticks have no PCM and must not contribute to level or RMS. */
static bool commit_capture(media_session_t *s, unsigned epoch, const uint8_t *data, bool priming, size_t valid)
{
    const uint32_t stamp = (uint32_t)(xiaotai_time_us() / 1000);
    media_lock();
    bool delivered = false;
    if (s->phase == RUNNING && s->cfg.transmit) {
        if (epoch != s->epoch) {
            if (s->silence) publish_capture_locked(s, NULL, stamp);
        } else if (data && !s->silence) {
            measure(&s->input_energy, &s->diag.input_samples, &s->diag.input_rms,
                    s->input + XIAOTAI_MEDIA_BOARD_FRAME - valid, valid);
            delivered = publish_capture_locked(s, data, stamp);
            if (delivered && s->shared_ptt && !s->ptt.pcma) s->ptt.pcma = xiaotai_time_us();
        } else if (data || priming) {
            publish_capture_locked(s, NULL, stamp);
        }
    }
    media_unlock();
    return delivered;
}

static void capture(void *arg)
{
    media_session_t *s = arg;
    const xiaotai_audio_input_t *m = s->mic;
    const size_t bytes = XIAOTAI_MEDIA_BOARD_FRAME * m->desc.channels * sizeof(int16_t);
    uint32_t last = 0;
    unsigned consec_read_err = 0, backlog_reads = 0;
    int64_t next_err_log_us = 0;
    int64_t next_summary_us = 0;
    uint64_t slot_sum_sq[4] = {0};
    uint32_t slot_samples = 0;
    uint64_t aec_out_sum_sq = 0;
    uint32_t aec_out_samples = 0;
    uint32_t win_read_err = 0;
    uint32_t win_overruns = 0;
    uint32_t win_pub_cnt = 0;
#ifdef XT_DEVICE_WAKE
    const bool listening = xt_local_enabled(s->generation);
    uint64_t sequence = 0;
#endif
    unsigned filter_epoch = 0;
    xiaotai_media_bridge_t bridge = {0};
    media_lock();
    while (s->phase == STARTING || s->launching) media_wait_locked(MEDIA_INPUT, XIAOTAI_WAIT_FOREVER);
    bool resuming = s->resuming;
    unsigned settle = s->settle_remaining;
    while (s->phase == RUNNING && !s->park_input) {
        unsigned epoch = s->epoch;
        bool transmit = s->cfg.transmit;
        bool silence = s->silence;
        media_unlock();
        if (epoch != filter_epoch) {
            capture_boundary(s, &bridge);
            filter_epoch = epoch;
        }
        if (transmit && !bridge.open) {
            xiaotai_media_bridge_open(&bridge);
            if (!settle) last = overruns(m);
            next_summary_us = 0;
            memset(slot_sum_sq, 0, sizeof slot_sum_sq);
            slot_samples = 0;
            aec_out_sum_sq = 0;
            aec_out_samples = 0;
            win_read_err = 0;
            win_overruns = 0;
            win_pub_cnt = 0;
        }
        size_t got = 0;
        const int64_t read_start = xiaotai_time_us();
        xiaotai_err_t err = m->read(m->self, s->input, bytes, &got);
        bool bad = err || got != bytes;
        /* Preemption can mask a fast read. Count either backlog signal once per frame. */
        const int64_t half_frame_us = 500000LL * XIAOTAI_MEDIA_BOARD_FRAME / XIAOTAI_MEDIA_BOARD_RATE;
        const bool watch_backlog = !bad && transmit && s->aec;
        const bool immediate = watch_backlog && xiaotai_time_us() - read_start < half_frame_us;
        bool settling = settle != 0;
        uint32_t delta = 0;
#ifdef XT_DEVICE_WAKE
        if (listening) {
            ++sequence; /* Dropped reads must break detector continuity. */
            if (!bad && settling) --settle;
        } else
#endif
        if (settling) {
            /* Complete listening reads also warm the shared converter. */
            if (!bad && (transmit || s->shared_ptt)) {
                --settle;
                if (!settle && transmit) last = overruns(m);
            }
        } else if (transmit) {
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
        backlog_reads = watch_backlog && (immediate || delta > 0) ? backlog_reads + 1U : 0U;
        media_lock();
        if (bad) media_add(&s->diag.audio_read_errors, 1);
        media_add(&s->diag.capture_overruns, delta);
        s->sampling_overruns = false;
        if (epoch != s->epoch) media_wake(MEDIA_CAPTURE_DRAIN);
        bool admit = transmit && !settling && epoch == s->epoch && s->phase == RUNNING;
#ifdef XT_DEVICE_WAKE
        bool observe = listening && !bad && !settling && !silence && !s->silence &&
                       epoch == s->epoch && s->phase == RUNNING;
#endif
        if (admit && !bad && !silence && s->shared_ptt && !s->ptt.sample) s->ptt.sample = xiaotai_time_us();
        media_unlock();
        if (bad) {
            ++consec_read_err;
            ++win_read_err;
            capture_backoff(s, epoch, err, got, bytes, consec_read_err, &next_err_log_us);
        } else {
#ifdef XT_DEVICE_WAKE
            if (observe) {
                for (size_t i = 0; i < XIAOTAI_MEDIA_BOARD_FRAME; ++i)
                    s->input[i] = s->input[i * m->desc.channels + s->slot];
                xt_listener_observe(&(xt_pcm_observation_t){
                    .pcm = s->input, .generation = s->generation, .sequence = sequence,
                    .pts_us = (uint64_t)xiaotai_time_us()});
            }
#endif
            consec_read_err = 0;
            win_overruns += delta;
            if (admit) {
                const unsigned ch = m->desc.channels;
                const unsigned tracked_ch = ch < 4U ? ch : 4U;
                for (size_t i = 0; i < XIAOTAI_MEDIA_BOARD_FRAME; ++i) {
                    for (unsigned c = 0; c < tracked_ch; ++c) {
                        const int32_t v = s->input[i * ch + c];
                        slot_sum_sq[c] += (uint32_t)(v * v);
                    }
                }
                slot_samples += XIAOTAI_MEDIA_BOARD_FRAME;
            }
            /* Keep the physical read and reference clock running. Muted
             * speech must not enter the stateful filter or its FIFO. */
            if (admit && silence) memset(s->input, 0, bytes);
            size_t valid = admit ? capture_pcm(s, epoch, resuming) : 0;
            uint8_t data[XIAOTAI_PCMA_UP_BYTES];
            size_t n = 0;
#if MEDIA_HAS_DEVICES
            if (s->aec && s->aec->failed) resuming = false;
#endif
            if (valid) {
                resuming = false;
                for (size_t i = XIAOTAI_MEDIA_BOARD_FRAME - valid; i < XIAOTAI_MEDIA_BOARD_FRAME; ++i) {
                    const int32_t v = s->input[i];
                    aec_out_sum_sq += (uint32_t)(v * v);
                }
                aec_out_samples += valid;
                xiaotai_media_bridge_uplink(&bridge, s->input, XIAOTAI_MEDIA_BOARD_FRAME, data, sizeof data, &n);
            }
            if (transmit && commit_capture(s, epoch, n == sizeof data ? data : NULL, resuming, valid)) {
                ++win_pub_cnt;
                report_level(s, s->input + XIAOTAI_MEDIA_BOARD_FRAME - valid, valid, true);
            }
        }
        if (transmit) {
            const int64_t now_us = xiaotai_time_us();
            if (!next_summary_us) next_summary_us = now_us + 2000000LL;
            if (now_us >= next_summary_us) {
                next_summary_us = now_us + 2000000LL;
                uint16_t slot_rms[4] = {0};
                if (slot_samples) {
                    for (unsigned c = 0; c < 4U; ++c) slot_rms[c] = rms_u16(slot_sum_sq[c], slot_samples);
                }
                const uint16_t aec_out_rms = aec_out_samples ? rms_u16(aec_out_sum_sq, aec_out_samples) : 0U;
                bool aec_failed = false;
#if MEDIA_HAS_DEVICES
                aec_failed = s->aec && s->aec->failed;
#endif
                XIAOTAI_LOGD("media",
                             "audio cap summary gen=%lu ch=%u mic_slot=%u ref_slot=%u "
                             "slot_rms=[%u,%u,%u,%u] aec_out_rms=%u read_err=%u overruns=%u aec_failed=%d pub_cnt=%u",
                             (unsigned long)s->generation, (unsigned)m->desc.channels, s->slot, s->reference,
                             (unsigned)slot_rms[0], (unsigned)slot_rms[1], (unsigned)slot_rms[2],
                             (unsigned)slot_rms[3], (unsigned)aec_out_rms, (unsigned)win_read_err,
                             (unsigned)win_overruns, aec_failed ? 1 : 0, (unsigned)win_pub_cnt);
                memset(slot_sum_sq, 0, sizeof slot_sum_sq);
                slot_samples = 0;
                aec_out_sum_sq = 0;
                aec_out_samples = 0;
                win_read_err = 0;
                win_overruns = 0;
                win_pub_cnt = 0;
            }
        }
        media_lock();
        if (backlog_reads == 2U) {
            backlog_reads = 0;
            if (s->phase == RUNNING && !s->park_input && epoch == s->epoch) media_wait_locked(MEDIA_INPUT, 2);
        }
    }
    xiaotai_media_bridge_close(&bridge);
    s->settle_remaining = settle;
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
    while (s->phase == STOPPING && !s->deadline) media_wait_locked(MEDIA_OUTPUT, XIAOTAI_WAIT_FOREVER);
    bool drop = s->deadline && xiaotai_time_us() >= s->deadline;
    if (drop && s->deadline > 0) s->timeout = true;
    drop = drop || s->flush_pending;
    media_unlock();
    return drop;
}

/* Arrivals may wake an idle player but must not shorten a hardware
 * pacing interval. A draining stop also bounds that interval. */
static void pace_output(media_session_t *s, int64_t until)
{
    media_lock();
    while (!s->flush_pending && !s->park_output) {
        if (s->phase == STOPPING && !s->deadline) break;
        if (s->deadline && until > s->deadline) until = s->deadline;
        int64_t left = until - xiaotai_time_us();
        if (left <= 0) break;
        media_wait_locked(MEDIA_OUTPUT, (uint32_t)((left + 999) / 1000));
    }
    media_unlock();
}

/* A later failure cannot undo a block already accepted by the speaker. */
static size_t write_samples(media_session_t *s, const int16_t *samples, size_t n, bool decoded)
{
    size_t written = 0;
    const xiaotai_audio_output_t *p = s->speaker;
    size_t limit = p->info.max_write_frames;
    if (!limit || limit > XIAOTAI_MEDIA_BOARD_FRAME) limit = XIAOTAI_MEDIA_BOARD_FRAME;
    while (n && !expired(s)) {
        size_t block = n < limit ? n : limit;
        if (samples) memcpy(s->output, samples, block * sizeof(*samples));
        else memset(s->output, 0, block * sizeof(*s->output));
        bool setup_failed = apply(s) != XIAOTAI_OK;
        if (expired(s)) return written;
        bool mixed = xt_mix_block(&s->mix, s->output, block);
        media_lock();
        bool silent = s->muted || !s->volume;
        media_unlock();
        if (silent) memset(s->output, 0, block * sizeof(*s->output));
        /* HAL gain and hardware echo reference both see this final mix. */
        size_t slots = block * p->desc.channels;
        if (p->desc.channels > 1)
            for (size_t i = slots; i-- > 0;) s->output[i] = s->output[i / p->desc.channels];
        bool failed = setup_failed || p->write(p->self, s->output, slots * sizeof(int16_t));
        if (mixed) xt_mix_done(&s->mix, !failed);
        if (failed) {
            media_lock();
            if (!setup_failed) media_add(&s->diag.playback_write_errors, 1);
            if (decoded) media_add(&s->diag.audio_drops, 1);
            media_unlock();
            media_fault(s);
            if (!samples) pace_output(s, xiaotai_time_us() + 1000);
            return written;
        }
        written += block;
        if (!(p->info.flags & XIAOTAI_AUDIO_OUTPUT_PACED)) {
            int64_t until = xiaotai_time_us() + (int64_t)block * 1000000 / XIAOTAI_MEDIA_BOARD_RATE;
            pace_output(s, until);
            if (expired(s)) return written;
        }
        if (samples) samples += block;
        n -= block;
    }
    return written;
}

#if XIAOTAI_DEVICE_PLAYOUT
/* Sleep to the next playout or partial-frame deadline. Submissions,
 * flush and stop can change the decision before either timer expires. */
static void wait_playout_locked(media_session_t *s, bool continuous)
{
    const DevicePlayout *p = &s->playout;
    if (s->flush_pending || s->park_output || (s->count && playout_can_feed(p))) return;
    int64_t now_us = xiaotai_time_us();
    uint32_t now = (uint32_t)(now_us / 1000);
    uint32_t wait = XIAOTAI_WAIT_FOREVER;
    if (s->phase == STOPPING) {
        if (s->deadline <= now_us || (!p->filled && !p->jitter.count)) return;
        wait = (uint32_t)((s->deadline - now_us + 999) / 1000);
    }
    if (p->filled) {
        uint32_t age = now - p->arrival;
        if (age >= 40) return;
        if (40 - age < wait) wait = 40 - age;
    }
    const Jitter *q = &p->jitter;
    if (q->started && (continuous || q->count || q->empty_losses < 5)) {
        int32_t left = (int32_t)(q->base_ms + q->stats.target_ms - now);
        if (left <= 0) return;
        if ((uint32_t)left < wait) wait = (uint32_t)left;
    }
    media_wait_locked(MEDIA_OUTPUT, wait);
}

/* Read on the playback owner only, outside the media lock. Depth in 20 ms frames. */
static void log_playout(const media_session_t *s)
{
    JitterSnapshot j = xt_jitter_snapshot(&s->playout.jitter);
    XIAOTAI_LOGI("media", "gen=%lu playout depth=%u target=%u played=%lu plc=%lu reordered=%lu late=%lu overflow=%lu",
                 (unsigned long)s->generation, j.current_depth, j.target_depth, (unsigned long)j.popped,
                 (unsigned long)j.plc_needed, (unsigned long)j.reordered, (unsigned long)j.late_drop,
                 (unsigned long)j.overflow_drop);
}
#endif

static void write_finished_locked(media_session_t *s)
{
    s->writing = false;
    if (s->park_output) media_wake(MEDIA_CONTROL);
}

static void playback(void *arg)
{
    media_session_t *s = arg;
    xiaotai_media_bridge_t bridge = {0};
    xiaotai_media_bridge_open(&bridge);
    media_lock();
    while (s->phase == STARTING) media_wait_locked(MEDIA_OUTPUT, XIAOTAI_WAIT_FOREVER);
    bool continuous = s->policy == XIAOTAI_PLAYBACK_CONTINUOUS;
#if XIAOTAI_DEVICE_PLAYOUT
    DevicePlayout *p = &s->playout;
    unsigned ticks = 0;
    playout_reset(p);
    while (s->phase == RUNNING || s->count || p->jitter.count || p->filled) {
#else
    const bool burst = s->policy == XIAOTAI_PLAYBACK_BURST;
    bool primed = false;
    bool padded = false;
    unsigned fade_pos = 0;
    int64_t burst_tail_us = 0;
    while (s->phase == RUNNING || s->count) {
#endif
        if (s->flush_pending) {
            /* Only this worker owns the bridge and the decoded block.
             * Acknowledge before dequeuing any post-flush samples. */
            xiaotai_media_bridge_close(&bridge);
            xiaotai_media_bridge_open(&bridge);
#if XIAOTAI_DEVICE_PLAYOUT
            playout_reset(p);
#else
            primed = false;
            padded = false;
            fade_pos = 0;
            burst_tail_us = 0;
#endif
            s->flush_pending = false;
            media_wake(MEDIA_PLAYBACK_FLUSH);
        }
        audio_packet_t packet;
        packet.size = 0;
#if XIAOTAI_DEVICE_PLAYOUT
        if (s->park_output) {
            media_wait_locked(MEDIA_OUTPUT, XIAOTAI_WAIT_FOREVER);
            continue;
        }
        uint32_t clocks[2] = {0};
        if (s->count && playout_can_feed(p)) {
            for (unsigned i = 0; i < PACKET_CLOCK_WORDS; ++i) {
                clocks[i / 2] |= (uint32_t)s->queue[s->head] << (16 * (i % 2));
                if (++s->head == s->capacity) s->head = 0;
            }
#else
        if ((continuous || burst) && !primed && s->count) {
            const unsigned need = continuous ? PRIME_BYTES : BURST_PRIME_BYTES;
            primed = s->queued >= need || !s->prime_deadline || xiaotai_time_us() >= s->prime_deadline;
        }
        /* Draining bypasses priming. Continuous emits silence when an active queue empties;
         * burst stays primed while hardware DMA is still playing out, and only resets
         * priming/fade-in and the upsampler delay line after DMA tail + idle grace elapses. */
        if (s->park_output ||
            (s->phase == RUNNING && !s->mix.mixing && (continuous ? !primed : (!s->count || (burst && !primed))))) {
            uint32_t wait = XIAOTAI_WAIT_FOREVER;
            if (!s->park_output) {
                if (burst && !s->count && primed) {
                    const int64_t now = xiaotai_time_us();
                    const int64_t left = burst_tail_us ? (burst_tail_us + (int64_t)BURST_IDLE_GRACE_US) - now : 0;
                    if (left > 0) {
                        wait = (uint32_t)((left + 999) / 1000);
                    } else {
                        memset(bridge.up.history, 0, sizeof bridge.up.history);
                        primed = false;
                        s->prime_deadline = 0;
                        fade_pos = 0;
                        burst_tail_us = 0;
                    }
                } else if ((continuous || burst) && s->count && s->prime_deadline) {
                    int64_t left = s->prime_deadline - xiaotai_time_us();
                    if (left <= 0) continue;
                    wait = (uint32_t)((left + 999) / 1000);
                }
            }
            media_wait_locked(MEDIA_OUTPUT, wait);
            continue;
        }
        if (s->count && (!(continuous || burst) || primed || s->phase != RUNNING)) {
#endif
            uint16_t sample;
            do {
                sample = s->queue[s->head];
                packet.data[packet.size++] = (uint8_t)sample;
                if (++s->head == s->capacity) s->head = 0;
            } while (!(sample & PACKET_END));
            s->queued -= packet.size + PACKET_CLOCK_WORDS;
            --s->count;
        }
        s->writing = true;
        media_unlock();
        if (expired(s)) {
            media_lock();
            write_finished_locked(s);
            if (s->flush_pending) continue;
            break;
        }
#if XIAOTAI_DEVICE_PLAYOUT
        if (packet.size) {
            JitterFrame frame = {.data = packet.data, .size = (unsigned)packet.size, .media_ms = clocks[0]};
            playout_feed(p, frame, clocks[1]);
            media_lock();
            write_finished_locked(s);
            continue;
        }
        int16_t pcm[XIAOTAI_MEDIA_BOARD_FRAME];
        size_t n = XIAOTAI_MEDIA_BOARD_FRAME;
        JitterResult result = playout_render(p, (uint32_t)(xiaotai_time_us() / 1000), continuous, &bridge, pcm);
        if (result == XT_JITTER_WAIT) {
            media_lock();
            bool fill = s->mix.mixing && s->speaker && s->speaker_open && s->enabled;
            if (fill) {
                media_unlock();
                write_samples(s, NULL, XIAOTAI_MEDIA_BOARD_FRAME, false);
                media_lock();
            }
            write_finished_locked(s);
            if (!fill) wait_playout_locked(s, continuous);
            continue;
        }
        if (ticks++ % 250 == 0) log_playout(s);
        const bool decoded = result == XT_JITTER_PLAY;
#else
        const bool decoded = true;
        if (!packet.size) {
            bool reset_burst = false;
            if (s->speaker && s->speaker_open && s->enabled) {
                size_t wrote = write_samples(s, NULL, XIAOTAI_MEDIA_BOARD_FRAME, false);
                if ((continuous || burst) && wrote && !padded) {
                    /* Silence bypasses up2. Clear only its delay line, not clipping or
                     * continuous priming. Burst resets priming so the next utterance
                     * still completes its 60 ms prebuffer. */
                    memset(bridge.up.history, 0, sizeof bridge.up.history);
                    padded = true;
                    if (burst) {
                        fade_pos = 0;
                        burst_tail_us = 0;
                        reset_burst = primed;
                    }
                }
            }
            media_lock();
            if (reset_burst && !s->flush_pending) {
                primed = false;
                s->prime_deadline = s->count ? xiaotai_time_us() + BURST_PRIME_TIMEOUT_US : 0;
            }
            write_finished_locked(s);
            if (!s->enabled && !s->count && !s->flush_pending && s->phase == RUNNING)
                media_wait_locked(MEDIA_OUTPUT, XIAOTAI_WAIT_FOREVER);
            continue;
        }
        int16_t pcm[2 * XIAOTAI_PCMA_DOWN_MAX];
        size_t n = 0;
        xiaotai_media_bridge_downlink(&bridge, packet.data, packet.size, pcm, 2 * XIAOTAI_PCMA_DOWN_MAX, &n);
        if (burst && fade_pos < BURST_FADE_SAMPLES) {
            size_t limit = BURST_FADE_SAMPLES - fade_pos;
            if (limit > n) limit = n;
            for (size_t i = 0; i < limit; ++i)
                pcm[i] = (int16_t)(((int32_t)pcm[i] * (int32_t)(fade_pos + i)) / (int32_t)BURST_FADE_SAMPLES);
            fade_pos += (unsigned)limit;
        }
        padded = false;
#endif
        /* Concealment keeps the DAC running without reporting received audio. */
        if (decoded) {
            media_lock();
            measure(&s->decoded_energy, &s->diag.decoded_samples, &s->diag.decoded_rms, pcm, n);
            if (s->speaker && !s->enabled) media_add(&s->diag.audio_drops, 1);
            media_unlock();
            report_level(s, pcm, n, false);
        }
        if (s->speaker && s->speaker_open && s->enabled) {
#if !XIAOTAI_DEVICE_PLAYOUT
            const int64_t write_start_us = burst ? xiaotai_time_us() : 0;
            const size_t written = write_samples(s, pcm, n, decoded);
            if (burst && written) {
                const int64_t base = burst_tail_us > write_start_us ? burst_tail_us : write_start_us;
                burst_tail_us = base + (int64_t)written * 1000000LL / XIAOTAI_MEDIA_BOARD_RATE;
            }
#else
            (void)write_samples(s, pcm, n, decoded);
#endif
        }
        media_lock();
        write_finished_locked(s);
    }
    media_unlock();
#if XIAOTAI_DEVICE_PLAYOUT
    log_playout(s);
#endif
    if (bridge.stats.frames_down && s->speaker && s->speaker_open && s->enabled && s->speaker->flush_frames)
        write_samples(s, NULL, s->speaker->flush_frames(s->speaker->self), false);
    xiaotai_media_bridge_close(&bridge);
    media_finished(s);
}

#if MEDIA_HAS_DEVICES
static xiaotai_media_status_t open_filter(media_session_t *s)
{
#ifdef XT_DEVICE_WAKE
    /* Score-only capture has no playback reference or uplink. */
    if (xt_local_enabled(s->generation)) return XIAOTAI_MEDIA_OK;
#endif
    if (!s->aec || s->aec->handle) return XIAOTAI_MEDIA_OK;
    *s->aec = (media_aec_t){.block = s->aec->block};
    return media_error(xiaotai_hal_audio_aec_open(&format, &s->aec->handle));
}
#endif

static xiaotai_media_status_t open_input(media_session_t *s)
{
    if (input_terminal) return XIAOTAI_MEDIA_IO;
#if MEDIA_HAS_DEVICES
    xiaotai_media_status_t result = open_filter(s);
    if (result) return result;
#endif
    xiaotai_err_t err = s->mic->open(s->mic->self);
    if (err == XIAOTAI_ERR_INVALID_STATE) input_terminal = true;
    /* A live output in the same nonzero group keeps the converter and
     * its clock running. RX still closes to discard DMA, but only the
     * unfinished part of the original cold settle interval remains. */
    if (!s->speaker_open || !s->mic->info.group || s->mic->info.group != s->speaker->info.group)
        s->settle_remaining = (s->mic->info.settle_ms + 19U) / 20U;
    s->mic_open = !err;
    return media_error(err);
}

static xiaotai_media_status_t open_output(media_session_t *s)
{
    /* Start and shared restart can retry a failed rollback without prepare. */
    xiaotai_media_status_t prev = xt_pending_close();
    if (prev) return prev;
    const xiaotai_audio_output_t *p = s->speaker;
    xiaotai_err_t err = xt_output_open(p);
    if (err) return media_error(err);
    s->speaker_open = true;
    output_enable_attempted = false;
    s->output_dirty = true;
    if ((err = apply(s))) return media_error(err);
    if (p->set_enabled) {
        output_enable_attempted = true;
        err = p->set_enabled(p->self, true);
        if (err) {
            XIAOTAI_LOGW("media", "gen=%lu output enable failed: err=0x%x", (unsigned long)s->generation,
                         (unsigned)err);
            return media_error(err);
        }
    }
    s->enabled = true;
    return XIAOTAI_MEDIA_OK;
}

static bool close_output(media_session_t *s, bool clear_open_on_error)
{
    const xiaotai_audio_output_t *p = s->speaker;
    if (!p) {
        s->enabled = false;
        s->speaker_open = false;
        output_enable_attempted = false;
        return true;
    }
    bool ok = true;
    if ((s->enabled || output_enable_attempted) && p->set_enabled) {
        xiaotai_err_t disable_err = p->set_enabled(p->self, false);
        if (disable_err != XIAOTAI_OK) {
            record_cleanup_error(s, CLEANUP_OUTPUT_DISABLE, disable_err);
            ok = false;
        }
    }
    s->enabled = false;
    output_enable_attempted = false;
    if (s->speaker_open) {
        /* A shared restart retains ownership on failure. Only a relinquished
         * output may be retried by the pending-close path. */
        xiaotai_err_t close_err = clear_open_on_error ? xt_output_close(p) : p->close(p->self);
        if (close_err != XIAOTAI_OK) {
            record_cleanup_error(s, CLEANUP_OUTPUT_CLOSE, close_err);
            ok = false;
            if (clear_open_on_error) s->speaker_open = false;
        } else {
            s->speaker_open = false;
        }
    }
    return ok;
}

static xiaotai_media_status_t start_reader(media_session_t *s)
{
    s->capturing = true;
    xiaotai_media_status_t status = media_spawn(s, "media_input", capture);
    if (status) s->capturing = false;
    return status;
}

/* The epoch alone cannot date samples queued below read(). Park the reader,
 * then use the HAL close/drop guarantee. Keep the shared output clock
 * running for listen-first PTT and preserve the existing call paths. */
xiaotai_media_status_t media_refresh_capture_locked(media_session_t *s)
{
    s->resuming = s->cfg.transmit;
    bool shared = !s->resuming && s->speaker && s->mic->info.group && s->mic->info.group == s->speaker->info.group;
    if (input_terminal || (shared && xt_output_terminal())) return XIAOTAI_MEDIA_IO;
    const bool keep_output = shared && s->shared_ptt;
    const bool cycle_output = shared && !keep_output;
    if (keep_output)
        s->ptt = (media_ptt_t){.attempt = s->ptt.attempt + 1, .request = xiaotai_time_us(),
                               .overrun_base = s->diag.capture_overruns};
    s->park_input = true;
    s->park_output = cycle_output;
    media_wake(MEDIA_INPUT);
    if (cycle_output) media_wake(MEDIA_OUTPUT);
    while (s->capturing || (cycle_output && s->writing)) media_pause_locked();
    media_unlock();
    xiaotai_media_status_t result = XIAOTAI_MEDIA_OK;
#if MEDIA_HAS_DEVICES
    if (!close_filter(s)) result = XIAOTAI_MEDIA_IO;
    if (!result && keep_output) result = open_filter(s);
#endif
    if (keep_output) {
        /* Reader join and AEC allocation need no write fence. Wait only
         * here, at the last block before HAL input close/reopen. */
        media_lock();
        s->park_output = true;
        media_wake(MEDIA_OUTPUT);
        while (s->writing) media_pause_locked();
        media_unlock();
    }
    if (cycle_output && !close_output(s, false)) {
        if (!result) result = XIAOTAI_MEDIA_IO;
    }
    if (s->mic_open) {
        xiaotai_err_t mic_err = s->mic->close(s->mic->self);
        if (mic_err) {
            record_cleanup_error(s, CLEANUP_INPUT_CLOSE, mic_err);
            if (!result) result = XIAOTAI_MEDIA_IO;
        } else {
            s->mic_open = false;
        }
    }
    bool reopening = !result;
    if (reopening) result = open_input(s);
    if (cycle_output && !s->speaker_open) {
        xiaotai_media_status_t output = open_output(s);
        if (output) {
            (void)close_output(s, true);
            media_fault(s);
            if (!result) result = output;
        }
    }
    /* Hold the replacement reader until the controller commits the epoch.
     * The old reader has already released all access to its filter. */
    s->launching = true;
    if (!result) result = start_reader(s);
    if (result && (reopening || keep_output)) {
#if MEDIA_HAS_DEVICES
        (void)close_filter(s);
#endif
        if (reopening && s->mic_open) {
            xiaotai_err_t mic_err = s->mic->close(s->mic->self);
            if (mic_err) record_cleanup_error(s, CLEANUP_INPUT_CLOSE, mic_err);
            else s->mic_open = false;
        }
    }
    if (result && keep_output)
        XIAOTAI_LOGW("media", "gen=%llu ptt attempt=%u capture restart failed status=%d",
                     (unsigned long long)s->generation, s->ptt.attempt, (int)result);
    media_lock();
    s->launching = false;
    s->park_input = s->park_output = false;
    media_wake(MEDIA_INPUT);
    if (shared) media_wake(MEDIA_OUTPUT);
    return result;
}

xiaotai_media_status_t media_audio_start(media_session_t *s)
{
    if ((s->mic && input_terminal) || (s->speaker && xt_output_terminal())) return XIAOTAI_MEDIA_IO;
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
    if (!close_output(s, true)) s->io = true;
    if (s->mic_open) {
        xiaotai_err_t mic_err = s->mic->close(s->mic->self);
        if (mic_err != XIAOTAI_OK) {
            record_cleanup_error(s, CLEANUP_INPUT_CLOSE, mic_err);
            s->io = true;
        }
        s->mic_open = false;
    }
}
