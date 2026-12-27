// SPDX-License-Identifier: MIT
#pragma once
/* Private board assembly. Keep one zero-initialized group in static internal
 * RAM. Only board init supplies admission, after SDK startup, exclusive route
 * ownership and memory checks. Queries and init never start an audio device. */
#include "byle_pcm.h"
#include "xiaotai/port/os.h"

typedef struct {
    xiaotai_audio_input_t input;
    xiaotai_audio_output_t output;
    xiaotai_chip_query_t query;
    xt_byle_pcm_t pcm;
    xiaotai_critical_t owner_lock;
    bool owned, reading, writing;
    xt_byle_pair_t pair;
    uint32_t pos;
    uint64_t since;
    uint8_t volume;
    bool muted;
} xt_byle_audio_t;

/* The engine serializes each part, but its reader and writer can overlap.
 * Serialize only a single binding operation, never wait for data, playout
 * or the worker's exit while owning the group. No IRQ or callback entry. */
enum { XT_BYLE_IO_MS = 80 };

static inline bool xt_byle_retry(int64_t start)
{
    if (xiaotai_time_us() - start >= XT_BYLE_IO_MS * 1000) return false;
    xiaotai_delay_ms(1);
    return true;
}

static inline bool xt_byle_claim(xt_byle_audio_t *a, int64_t start)
{
    do {
        xiaotai_critical_enter(&a->owner_lock);
        bool acquired = !a->owned;
        if (acquired) a->owned = true;
        xiaotai_critical_exit(&a->owner_lock);
        if (acquired) return true;
    } while (xt_byle_retry(start));
    return false;
}

static inline void xt_byle_release(xt_byle_audio_t *a)
{
    xiaotai_critical_enter(&a->owner_lock);
    a->owned = false;
    xiaotai_critical_exit(&a->owner_lock);
}

static inline void xt_byle_reset_input(xt_byle_audio_t *a)
{
    a->pos = a->pair.samples = 0;
    a->pair.timestamp_us = 0;
}

static inline xiaotai_err_t xt_byle_open_part(xt_byle_audio_t *a, bool input)
{
    int64_t start = xiaotai_time_us();
    if (!xt_byle_claim(a, start)) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t rc = XIAOTAI_OK;
    if (input ? a->reading : a->writing) {
        rc = XIAOTAI_ERR_BUSY;
    } else if (!a->reading && !a->writing) {
        /* Finish any asynchronous rollback before trying to open again. */
        rc = xt_byle_pcm_stop(&a->pcm);
        if (!rc) rc = xt_byle_pcm_open(&a->pcm, &a->query, 0);
    } else if (!a->pcm.running) {
        rc = XIAOTAI_ERR_BUSY;
    }
    if (!rc) {
        if (input) {
            /* The speaker may have kept the rings running. Never expose a
             * loan or a partial block from before this capture session. */
            a->since = a->writing ? (uint64_t)xiaotai_time_us() : 0;
            xt_byle_reset_input(a);
            a->reading = true;
        } else {
            a->volume = 0;
            a->muted = false;
            a->writing = true;
        }
    }
    xt_byle_release(a);
    return rc;
}

static inline xiaotai_err_t xt_byle_open_input(void *self) { return xt_byle_open_part(self, true); }
static inline xiaotai_err_t xt_byle_open_output(void *self) { return xt_byle_open_part(self, false); }

static inline xiaotai_err_t xt_byle_close_part(xt_byle_audio_t *a, bool input)
{
    int64_t start = xiaotai_time_us();
    do {
        if (!xt_byle_claim(a, start)) return XIAOTAI_ERR_TIMEOUT;
        bool *opened = input ? &a->reading : &a->writing;
        xiaotai_err_t rc = XIAOTAI_OK;
        if (*opened) {
            if (!(input ? a->writing : a->reading)) rc = xt_byle_pcm_stop(&a->pcm);
            else if (!input) rc = xt_byle_pcm_cancel(&a->pcm);
            if (!rc) {
                if (input) xt_byle_reset_input(a);
                *opened = false;
            }
        }
        xt_byle_release(a);
        if (rc != XIAOTAI_ERR_TIMEOUT) return rc;
    } while (xt_byle_retry(start));
    return XIAOTAI_ERR_TIMEOUT;
}

static inline xiaotai_err_t xt_byle_close_input(void *self) { return xt_byle_close_part(self, true); }
static inline xiaotai_err_t xt_byle_close_output(void *self) { return xt_byle_close_part(self, false); }

static inline xiaotai_err_t xt_byle_next_pair(xt_byle_audio_t *a, int64_t start)
{
    xt_byle_pair_t *p = &a->pair;
    for (;;) {
        if (!xt_byle_claim(a, start)) return XIAOTAI_ERR_TIMEOUT;
        a->pos = p->samples = 0;
        xiaotai_err_t rc = xt_byle_pcm_read(&a->pcm, p);
        xt_byle_release(a);
        if (!rc && p->timestamp_us >= a->since) return XIAOTAI_OK;
        p->samples = 0;
        if (rc && rc != XIAOTAI_ERR_TIMEOUT) return rc;
        if (!xt_byle_retry(start)) return XIAOTAI_ERR_TIMEOUT;
    }
}

/* On failure the unreported prefix fits in the exhausted pair. Copy it
 * back before returning the buffer. Anchor its time at the next native
 * boundary: truncating the same duration in both directions preserves
 * that exact boundary even for odd frame counts at 16 kHz. */
static inline void xt_byle_restore(xt_byle_audio_t *a, const uint8_t *data,
                                   uint32_t frames, uint64_t next)
{
    xt_byle_pair_t *p = &a->pair;
    a->pos = 0;
    p->samples = frames;
    p->timestamp_us = next - frames * 1000000U / XT_BYLE_PCM_RATE;
    for (uint32_t i = 0; i < frames; ++i) {
        memcpy(&p->mic[i], data, sizeof(int16_t));
        data += sizeof(int16_t);
        memcpy(&p->reference[i], data, sizeof(int16_t));
        data += sizeof(int16_t);
    }
}

/* Reblock the native 256-frame pairs without padding or losing the tail.
 * A gap inside a read invalidates that read. Keep the newer pair intact. */
static inline xiaotai_err_t xt_byle_read(void *self, void *data, size_t capacity, size_t *size)
{
    xt_byle_audio_t *a = self;
    if (!data || !size) return XIAOTAI_ERR_INVALID_ARG;
    *size = 0;
    const size_t frame = 2 * sizeof(int16_t);
    if (!capacity || capacity % frame || capacity > XT_BYLE_PCM_MAX * frame)
        return XIAOTAI_ERR_INVALID_SIZE;
    if (!a->reading) return XIAOTAI_ERR_INVALID_STATE;
    int64_t start = xiaotai_time_us();
    xt_byle_pair_t *p = &a->pair;
    uint8_t *out = data;
    size_t done = 0;
    while (done < capacity) {
        if (a->pos == p->samples) {
            uint64_t next = p->timestamp_us + p->samples * 1000000U / XT_BYLE_PCM_RATE;
            xiaotai_err_t rc = xt_byle_next_pair(a, start);
            if (rc) {
                if (done) xt_byle_restore(a, out, (uint32_t)(done / frame), next);
                return rc;
            }
            if (done && next != p->timestamp_us) return XIAOTAI_ERR_INVALID_RESPONSE;
        }
        memcpy(out + done, &p->mic[a->pos], sizeof(int16_t));
        memcpy(out + done + sizeof(int16_t), &p->reference[a->pos], sizeof(int16_t));
        ++a->pos;
        done += frame;
    }
    *size = done;
    return XIAOTAI_OK;
}

static inline xiaotai_err_t xt_byle_volume(void *self, uint8_t percent)
{
    xt_byle_audio_t *a = self;
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (!a->writing) return XIAOTAI_ERR_INVALID_STATE;
    a->volume = percent;
    return XIAOTAI_OK;
}

static inline xiaotai_err_t xt_byle_mute(void *self, bool muted)
{
    xt_byle_audio_t *a = self;
    if (!a->writing) return XIAOTAI_ERR_INVALID_STATE;
    a->muted = muted;
    return XIAOTAI_OK;
}

/* Software attenuation only. No amplifier, discard or drain claim. The
 * binding owns the payload until completion or successful cancellation. */
static inline xiaotai_err_t xt_byle_write(void *self, void *data, size_t size)
{
    xt_byle_audio_t *a = self;
    if (!data) return XIAOTAI_ERR_INVALID_ARG;
    if (!size || size % 2 || size > sizeof(a->pcm.playback)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!a->writing) return XIAOTAI_ERR_INVALID_STATE;
    int64_t start = xiaotai_time_us();
    if (!xt_byle_claim(a, start)) return XIAOTAI_ERR_TIMEOUT;
    xiaotai_err_t rc = xt_byle_pcm_cancel(&a->pcm);
    if (!rc) {
        uint8_t gain = a->muted ? 0 : a->volume;
        rc = xt_byle_pcm_submit_gain(&a->pcm, data, size / sizeof(int16_t), (uint64_t)start, gain);
    }
    xt_byle_release(a);
    if (rc) return rc;
    do {
        if (!xt_byle_claim(a, start)) break;
        xiaotai_err_t result;
        rc = xt_byle_pcm_wait(&a->pcm, &result);
        xt_byle_release(a);
        if (!rc) return result;
        if (rc != XIAOTAI_ERR_TIMEOUT) return rc;
    } while (xt_byle_retry(start));
    /* A blocked native write cannot be undone. Ask it to stop, and keep
     * ownership until cancel succeeds here, on the next write or at close. */
    if (xt_byle_claim(a, start)) {
        (void)xt_byle_pcm_cancel(&a->pcm);
        xt_byle_release(a);
    }
    return XIAOTAI_ERR_TIMEOUT;
}

/* Once from board_ops.init, before HAL publishes the immutable parts.
 * The same static group is the context of the two board getters below. */
static inline void xt_byle_audio_init(xt_byle_audio_t *a, xiaotai_chip_query_t query, bool admitted)
{
    if (!admitted || !xt_byle_pcm_cap(&query)) return;
    xiaotai_critical_init(&a->owner_lock);
    a->query = query;
    a->input = (xiaotai_audio_input_t){
        .desc = {.encoding = XIAOTAI_AUDIO_PCM16, .rate_hz = XT_BYLE_PCM_RATE, .channels = 2,
                 .roles = {XIAOTAI_CHANNEL_MIC, XIAOTAI_CHANNEL_REFERENCE}},
        /* Fixed SDK gain level 10: -8 dB + 10 x 2 dB, excluding analog preamp. */
        .info = {.group = 1, .gain_db = 12, .gain_min_db = 12, .gain_max_db = 12,
                 .echo_coupling_db = XIAOTAI_AUDIO_COUPLING_UNKNOWN,
                 .block_frames = 256, .read_timeout_ms = XT_BYLE_IO_MS + 20},
        .open = xt_byle_open_input, .read = xt_byle_read, .close = xt_byle_close_input, .self = a,
    };
    a->output = (xiaotai_audio_output_t){
        .desc = {.encoding = XIAOTAI_AUDIO_PCM16, .rate_hz = XT_BYLE_PCM_RATE, .channels = 1,
                 .roles = {XIAOTAI_CHANNEL_MONO}},
        .info = {.group = 1, .flags = XIAOTAI_AUDIO_OUTPUT_PACED, .max_write_frames = XT_BYLE_PCM_MAX},
        .open = xt_byle_open_output, .write = xt_byle_write, .close = xt_byle_close_output,
        .set_volume = xt_byle_volume, .set_muted = xt_byle_mute, .self = a,
    };
}

static inline const xiaotai_audio_input_t *xt_byle_audio_input(void *ctx, size_t index)
{
    const xt_byle_audio_t *a = ctx;
    return !index && a && a->query ? &a->input : NULL;
}

static inline const xiaotai_audio_output_t *xt_byle_audio_output(void *ctx, size_t index)
{
    const xt_byle_audio_t *a = ctx;
    return !index && a && a->query ? &a->output : NULL;
}
