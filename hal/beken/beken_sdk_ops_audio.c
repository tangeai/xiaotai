// SPDX-License-Identifier: MIT
#include "beken_sdk_ops_internal.h"

#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/pcm.h"

/* -------------------------------------------------------- audio (PCM + amp) */

#define BK_AUDIO_RATE_HZ 16000U
#define BK_AUDIO_BLOCK_FRAMES 320U
#define BK_AUDIO_READ_TIMEOUT_MS 200U
#define BK_AUDIO_STASH_BYTES 2048U
/* Bound playback lead after a capture stall. Budget two playback blocks,
 * one for DAC DMA and three capture slots (port/beken/pcm.c). This is a
 * backlog limit, not a delay: the first complete block is readable at once. */
#define BK_AUDIO_AEC_REF_FRAMES 6U

/* Software loopback reference ring for Armino AEC:
 * - Lock and ring indices stay strictly in static internal RAM (zero PSRAM
 *   RTOS sync primitives or atomic locks).
 * - Sample storage (six frames + partial write + partial read staging =
 *   8 * 320 * 2 = 5,120 B) lives in XIAOTAI_MEM_BULK (PSRAM). */
static struct {
    xiaotai_mutex_t lock;
    bool lock_ready;
    int16_t *storage;
    int16_t *frames;
    int16_t *partial;
    int16_t *read_stage;
    size_t head;
    size_t count;
    size_t partial_count;
    size_t read_pos;
    size_t read_len;
    uint32_t overruns;
    uint32_t underruns;
} s_aec_ref;

static struct {
    const xiaotai_stream_ops_t *pcm;
    xiaotai_stream_t *stream;
    uint8_t *stash;
    size_t stash_pos;
    size_t stash_len;
    bool close_pending;
    uint32_t reads, bytes, varying;
    xiaotai_audio_stats_t stats;
} s_audio_in;

static xiaotai_err_t aec_ref_prepare(void)
{
    if (!s_aec_ref.lock_ready) {
        const xiaotai_err_t err = xiaotai_mutex_init(&s_aec_ref.lock);
        if (err != XIAOTAI_OK) return err;
        s_aec_ref.lock_ready = true;
    }
    if (!xiaotai_mutex_lock(&s_aec_ref.lock, XIAOTAI_WAIT_FOREVER)) {
        return XIAOTAI_ERR_BUSY;
    }
    if (!s_aec_ref.storage) {
        const size_t total_bytes = (BK_AUDIO_AEC_REF_FRAMES + 2U) * BK_AUDIO_BLOCK_FRAMES * sizeof(int16_t);
        int16_t *buf = (int16_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, total_bytes);
        if (!buf) {
            xiaotai_mutex_unlock(&s_aec_ref.lock);
            return XIAOTAI_ERR_NO_MEM;
        }
        memset(buf, 0, total_bytes);
        s_aec_ref.storage = buf;
        s_aec_ref.frames = buf;
        s_aec_ref.partial = buf + BK_AUDIO_AEC_REF_FRAMES * BK_AUDIO_BLOCK_FRAMES;
        s_aec_ref.read_stage = s_aec_ref.partial + BK_AUDIO_BLOCK_FRAMES;
    }
    s_aec_ref.head = 0U;
    s_aec_ref.count = 0U;
    s_aec_ref.partial_count = 0U;
    s_aec_ref.read_pos = 0U;
    s_aec_ref.read_len = 0U;
    xiaotai_mutex_unlock(&s_aec_ref.lock);
    return XIAOTAI_OK;
}

static void aec_ref_clear_and_maybe_free(bool release_storage)
{
    if (!s_aec_ref.lock_ready) return;
    if (!xiaotai_mutex_lock(&s_aec_ref.lock, XIAOTAI_WAIT_FOREVER)) return;
    s_aec_ref.head = 0U;
    s_aec_ref.count = 0U;
    s_aec_ref.partial_count = 0U;
    s_aec_ref.read_pos = 0U;
    s_aec_ref.read_len = 0U;
    if (release_storage && s_aec_ref.storage) {
        xiaotai_mem_free(s_aec_ref.storage);
        s_aec_ref.storage = NULL;
        s_aec_ref.frames = NULL;
        s_aec_ref.partial = NULL;
        s_aec_ref.read_stage = NULL;
    }
    xiaotai_mutex_unlock(&s_aec_ref.lock);
}

static void aec_ref_push(const int16_t *pcm, size_t samples)
{
    if (!s_aec_ref.lock_ready || !pcm || samples == 0U) return;
    if (!xiaotai_mutex_lock(&s_aec_ref.lock, XIAOTAI_WAIT_FOREVER)) return;
    if (!s_aec_ref.frames || !s_aec_ref.partial) {
        xiaotai_mutex_unlock(&s_aec_ref.lock);
        return;
    }
    while (samples > 0U) {
        size_t copy = BK_AUDIO_BLOCK_FRAMES - s_aec_ref.partial_count;
        if (copy > samples) copy = samples;
        memcpy(s_aec_ref.partial + s_aec_ref.partial_count, pcm, copy * sizeof(int16_t));
        s_aec_ref.partial_count += copy;
        pcm += copy;
        samples -= copy;
        if (s_aec_ref.partial_count == BK_AUDIO_BLOCK_FRAMES) {
            if (s_aec_ref.count == BK_AUDIO_AEC_REF_FRAMES) {
                /* The staged tail predates even the block being evicted. */
                s_aec_ref.read_pos = 0U;
                s_aec_ref.read_len = 0U;
                s_aec_ref.head = (s_aec_ref.head + 1U) % BK_AUDIO_AEC_REF_FRAMES;
                --s_aec_ref.count;
                ++s_aec_ref.overruns;
            }
            const size_t tail = (s_aec_ref.head + s_aec_ref.count) % BK_AUDIO_AEC_REF_FRAMES;
            memcpy(s_aec_ref.frames + tail * BK_AUDIO_BLOCK_FRAMES,
                   s_aec_ref.partial,
                   BK_AUDIO_BLOCK_FRAMES * sizeof(int16_t));
            ++s_aec_ref.count;
            s_aec_ref.partial_count = 0U;
        }
    }
    xiaotai_mutex_unlock(&s_aec_ref.lock);
}

static void aec_ref_interleave_inplace(int16_t *dst_interleaved, const int16_t *mic_src,
                                       size_t total_frames)
{
    size_t idx = 0U;
    if (s_aec_ref.lock_ready && xiaotai_mutex_lock(&s_aec_ref.lock, XIAOTAI_WAIT_FOREVER)) {
        while (idx < total_frames) {
            if (s_aec_ref.read_pos < s_aec_ref.read_len) {
                const size_t avail = s_aec_ref.read_len - s_aec_ref.read_pos;
                const size_t need = total_frames - idx;
                const size_t take = avail < need ? avail : need;
                const int16_t *ref_ptr = s_aec_ref.read_stage + s_aec_ref.read_pos;
                for (size_t i = 0U; i < take; ++i) {
                    const int16_t mic_val = mic_src[idx + i];
                    dst_interleaved[(idx + i) * 2U] = mic_val;
                    dst_interleaved[(idx + i) * 2U + 1U] = ref_ptr[i];
                }
                s_aec_ref.read_pos += take;
                if (s_aec_ref.read_pos == s_aec_ref.read_len) {
                    s_aec_ref.read_pos = 0U;
                    s_aec_ref.read_len = 0U;
                }
                idx += take;
            } else if (s_aec_ref.frames && s_aec_ref.count > 0U) {
                const int16_t *frame_ptr = s_aec_ref.frames + s_aec_ref.head * BK_AUDIO_BLOCK_FRAMES;
                const size_t need = total_frames - idx;
                if (need >= BK_AUDIO_BLOCK_FRAMES) {
                    for (size_t i = 0U; i < BK_AUDIO_BLOCK_FRAMES; ++i) {
                        const int16_t mic_val = mic_src[idx + i];
                        dst_interleaved[(idx + i) * 2U] = mic_val;
                        dst_interleaved[(idx + i) * 2U + 1U] = frame_ptr[i];
                    }
                    s_aec_ref.head = (s_aec_ref.head + 1U) % BK_AUDIO_AEC_REF_FRAMES;
                    --s_aec_ref.count;
                    idx += BK_AUDIO_BLOCK_FRAMES;
                } else if (s_aec_ref.read_stage) {
                    memcpy(s_aec_ref.read_stage, frame_ptr, BK_AUDIO_BLOCK_FRAMES * sizeof(int16_t));
                    s_aec_ref.head = (s_aec_ref.head + 1U) % BK_AUDIO_AEC_REF_FRAMES;
                    --s_aec_ref.count;
                    s_aec_ref.read_pos = 0U;
                    s_aec_ref.read_len = BK_AUDIO_BLOCK_FRAMES;
                } else {
                    break;
                }
            } else {
                ++s_aec_ref.underruns;
                break;
            }
        }
        xiaotai_mutex_unlock(&s_aec_ref.lock);
    }
    while (idx < total_frames) {
        const int16_t mic_val = mic_src[idx];
        dst_interleaved[idx * 2U] = mic_val;
        dst_interleaved[idx * 2U + 1U] = 0;
        ++idx;
    }
}

static bool audio_out_is_open(void);
static xiaotai_err_t audio_in_close(void *self);

static xiaotai_err_t audio_in_open(void *self)
{
    (void)self;
    /* A timed-out close retains ownership, but not a readable stream. */
    if (s_audio_in.close_pending) {
        const xiaotai_err_t rc = audio_in_close(self);
        if (rc != XIAOTAI_OK) return rc;
    }
    if (s_audio_in.stream) return XIAOTAI_OK;
    const xiaotai_stream_ops_t *pcm =
        (const xiaotai_stream_ops_t *)bk_ops_query(XIAOTAI_CHIP_PCM, sizeof(*pcm));
    if (!pcm || !pcm->open || !pcm->acquire || !pcm->release || !pcm->close) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    const xiaotai_err_t rerr = aec_ref_prepare();
    if (rerr != XIAOTAI_OK) return rerr;

    uint8_t *stash = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, BK_AUDIO_STASH_BYTES);
    if (!stash) {
        aec_ref_clear_and_maybe_free(!audio_out_is_open());
        return XIAOTAI_ERR_NO_MEM;
    }

    const xiaotai_stream_config_t cfg = {
        .struct_size = sizeof(cfg),
        .endpoint = 0U,
        .mode = XIAOTAI_PCM_CAPTURE,
        .format = XIAOTAI_FORMAT_S16LE,
        .rate_hz = BK_AUDIO_RATE_HZ,
        .channels = 1U,
    };
    uint32_t align = 0U;
    xiaotai_stream_t *stream = NULL;
    const xiaotai_err_t err = pcm->open(&cfg, &stream, &align);
    if (err != XIAOTAI_OK) {
        xiaotai_mem_free(stash);
        aec_ref_clear_and_maybe_free(!audio_out_is_open());
        return err;
    }
    s_audio_in.reads = s_audio_in.bytes = s_audio_in.varying = 0U;
    s_audio_in.pcm = pcm;
    s_audio_in.stream = stream;
    s_audio_in.stash = stash;
    s_audio_in.stash_pos = 0U;
    s_audio_in.stash_len = 0U;
    return XIAOTAI_OK;
}

static xiaotai_err_t audio_in_read(void *self, void *data, size_t capacity, size_t *size)
{
    (void)self;
    if (!data || !size || capacity == 0U || (capacity & 3U) != 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (s_audio_in.close_pending || !s_audio_in.stream || !s_audio_in.pcm || !s_audio_in.stash) return XIAOTAI_ERR_INVALID_STATE;
    *size = 0U;

    /* Assemble mono mic samples into the upper half of data, then interleave
     * forward in-place with software reference samples: for every k < N,
     * write indices 2*k and 2*k+1 never overtake unread source index N+k. */
    const size_t total_frames = capacity / (2U * sizeof(int16_t));
    const size_t mic_bytes = total_frames * sizeof(int16_t);
    uint8_t *mic_dst = (uint8_t *)data + mic_bytes;
    size_t filled = 0U;
    const int64_t deadline_us = xiaotai_time_us() + (int64_t)BK_AUDIO_READ_TIMEOUT_MS * 1000LL;

    while (filled < mic_bytes) {
        if (s_audio_in.stash_pos < s_audio_in.stash_len) {
            const size_t avail = s_audio_in.stash_len - s_audio_in.stash_pos;
            const size_t need = mic_bytes - filled;
            const size_t take = avail < need ? avail : need;
            memcpy(mic_dst + filled, s_audio_in.stash + s_audio_in.stash_pos, take);
            s_audio_in.stash_pos += take;
            if (s_audio_in.stash_pos == s_audio_in.stash_len) {
                s_audio_in.stash_pos = 0U;
                s_audio_in.stash_len = 0U;
            }
            filled += take;
            continue;
        }

        uint32_t wait_ms = BK_AUDIO_READ_TIMEOUT_MS;
        if (filled > 0U) {
            const int64_t left_us = deadline_us - xiaotai_time_us();
            if (left_us <= 0) {
                return XIAOTAI_ERR_TIMEOUT;
            }
            wait_ms = (uint32_t)((left_us + 999LL) / 1000LL);
        }

        xiaotai_loan_t *loan = NULL;
        const uint8_t *buf = NULL;
        xiaotai_buffer_t info = {.struct_size = sizeof(info)};
        const xiaotai_err_t err = s_audio_in.pcm->acquire(s_audio_in.stream, &loan, &buf, &info, wait_ms);
        if (err != XIAOTAI_OK) {
            if (err != XIAOTAI_ERR_TIMEOUT) ++s_audio_in.stats.errors;
            return err;
        }
        if (!buf || info.bytes == 0U || (info.bytes & 1U) != 0U) {
            (void)s_audio_in.pcm->release(loan);
            ++s_audio_in.stats.errors;
            return XIAOTAI_ERR_INVALID_SIZE;
        }

        const size_t need = mic_bytes - filled;
        const size_t take = info.bytes < need ? info.bytes : need;
        memcpy(mic_dst + filled, buf, take);
        filled += take;

        const size_t leftover = info.bytes - take;
        if (leftover > 0U) {
            if (leftover > BK_AUDIO_STASH_BYTES) {
                (void)s_audio_in.pcm->release(loan);
                ++s_audio_in.stats.errors;
                return XIAOTAI_ERR_INVALID_SIZE;
            }
            memcpy(s_audio_in.stash, buf + take, leftover);
            s_audio_in.stash_pos = 0U;
            s_audio_in.stash_len = leftover;
        }
        (void)s_audio_in.pcm->release(loan);
    }

    int16_t *dst_samples = (int16_t *)data;
    /* Count nonconstant microphone blocks before mixing in the reference.
     * No samples or amplitude values leave the audio path. */
    const int16_t *mic = dst_samples + total_frames;
    for (size_t i = 1; i < total_frames; ++i) {
        if (mic[i] != mic[0]) {
            ++s_audio_in.varying;
            break;
        }
    }
    aec_ref_interleave_inplace(dst_samples, dst_samples + total_frames, total_frames);
    ++s_audio_in.reads;
    s_audio_in.bytes += (uint32_t)mic_bytes;
    *size = capacity;
    return XIAOTAI_OK;
}

static xiaotai_err_t audio_in_close(void *self)
{
    (void)self;
    if (!s_audio_in.stream || !s_audio_in.pcm) return XIAOTAI_OK;
    const xiaotai_err_t err = s_audio_in.pcm->close(s_audio_in.stream, 1000U);
    s_audio_in.close_pending = err != XIAOTAI_OK;
    XIAOTAI_LOGI("bk_pcm", "capture close reads=%lu mic_bytes=%lu rc=%d varying=%lu",
                 (unsigned long)s_audio_in.reads, (unsigned long)s_audio_in.bytes, (int)err,
                 (unsigned long)s_audio_in.varying);
    if (err == XIAOTAI_OK) {
        s_audio_in.stream = NULL;
        xiaotai_mem_free(s_audio_in.stash);
        s_audio_in.stash = NULL;
        s_audio_in.stash_pos = 0U;
        s_audio_in.stash_len = 0U;
        aec_ref_clear_and_maybe_free(!audio_out_is_open());
    }
    return err;
}

static void audio_in_stats(void *self, xiaotai_audio_stats_t *stats)
{
    (void)self;
    if (stats) *stats = s_audio_in.stats;
}

static const xiaotai_audio_input_t s_audio_input_part = {
    .desc = {
        .encoding = XIAOTAI_AUDIO_PCM16,
        .rate_hz = BK_AUDIO_RATE_HZ,
        .channels = 2U,
        .roles = {XIAOTAI_CHANNEL_MIC, XIAOTAI_CHANNEL_REFERENCE},
        .frame_ms = 0U,
    },
    .info = {
        .gain_db = 0,
        .gain_min_db = 0,
        .gain_max_db = 0,
        .gain_step_db = 0U,
        .echo_coupling_db = XIAOTAI_AUDIO_COUPLING_UNKNOWN,
        /* The reference is software loopback. Closing capture destroys the
         * ADC stream even while playback runs, so every open must settle. */
        .group = 0U,
        .settle_ms = 20U,
        .read_timeout_ms = 200U,
        .block_frames = BK_AUDIO_BLOCK_FRAMES,
    },
    .open = audio_in_open,
    .read = audio_in_read,
    .close = audio_in_close,
    .set_gain_db = NULL,
    .stats = audio_in_stats,
    .self = &s_audio_in,
};

static struct {
    const xiaotai_stream_ops_t *pcm;
    const xiaotai_gpio_ops_t *gpio;
    xiaotai_stream_t *stream;
#if defined(XIAOTAI_SDK_AUDIO_AMP_POWER_PIN) && defined(XIAOTAI_SDK_AUDIO_AMP_PLAY_PIN)
    xiaotai_gpio_t *amp_power;
    xiaotai_gpio_t *amp_play;
#elif defined(XIAOTAI_SDK_AUDIO_AMP_ENABLE_PIN)
    xiaotai_gpio_t *amp_enable;
#endif
    uint8_t volume;
    bool muted;
    bool enabled;
    xiaotai_audio_stats_t stats;
} s_audio_out = {.volume = 100U};

static bool audio_out_is_open(void)
{
    return s_audio_out.stream != NULL;
}

xiaotai_err_t bk_ops_amp_init_pins(void)
{
    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)bk_ops_query(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    if (!gpio || !gpio->open || !gpio->write || !gpio->close) return XIAOTAI_ERR_NOT_SUPPORTED;
    s_audio_out.gpio = gpio;

#if defined(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN)
    {
        const xiaotai_err_t rerr = bk_ops_ensure_shared_rail(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN);
        if (rerr != XIAOTAI_OK) return rerr;
    }
#endif

#if defined(XIAOTAI_SDK_AUDIO_AMP_POWER_PIN) && defined(XIAOTAI_SDK_AUDIO_AMP_PLAY_PIN)
    if (!s_audio_out.amp_play) {
        const bool play_idle = (XIAOTAI_SDK_AUDIO_AMP_PLAY_ACTIVE_LOW != 0);
        const xiaotai_err_t err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_AUDIO_AMP_PLAY_PIN, play_idle,
                                                &s_audio_out.amp_play);
        if (err != XIAOTAI_OK) return err;
    }
    if (!s_audio_out.amp_power) {
        const xiaotai_err_t err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_AUDIO_AMP_POWER_PIN, false,
                                                &s_audio_out.amp_power);
        if (err != XIAOTAI_OK) {
            bk_ops_close_gpio(gpio, &s_audio_out.amp_play);
            return err;
        }
    }
#elif defined(XIAOTAI_SDK_AUDIO_AMP_ENABLE_PIN)
    if (!s_audio_out.amp_enable) {
        const bool idle = (XIAOTAI_SDK_AUDIO_AMP_ENABLE_ACTIVE_LOW != 0);
        const xiaotai_err_t err = bk_ops_open_gpio_out(gpio, XIAOTAI_SDK_AUDIO_AMP_ENABLE_PIN, idle,
                                                &s_audio_out.amp_enable);
        if (err != XIAOTAI_OK) return err;
    }
#endif
    return XIAOTAI_OK;
}

static xiaotai_err_t audio_out_set_enabled(void *self, bool enabled)
{
    (void)self;
    if (!s_audio_out.gpio) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t err = XIAOTAI_OK;
#if defined(XIAOTAI_SDK_AUDIO_AMP_POWER_PIN) && defined(XIAOTAI_SDK_AUDIO_AMP_PLAY_PIN)
    const uint32_t play_val = (enabled != (XIAOTAI_SDK_AUDIO_AMP_PLAY_ACTIVE_LOW != 0)) ? 1U : 0U;
    if (enabled) {
        err = (xiaotai_err_t)s_audio_out.gpio->write(s_audio_out.amp_power, 1U, 50U);
        if (err == XIAOTAI_OK) {
            xiaotai_delay_ms(20U);
            err = (xiaotai_err_t)s_audio_out.gpio->write(s_audio_out.amp_play, play_val, 50U);
        }
        if (err == XIAOTAI_OK) xiaotai_delay_ms(5U);
    } else {
        err = (xiaotai_err_t)s_audio_out.gpio->write(s_audio_out.amp_play, play_val, 50U);
        if (err == XIAOTAI_OK) {
            err = (xiaotai_err_t)s_audio_out.gpio->write(s_audio_out.amp_power, 0U, 50U);
        }
    }
#elif defined(XIAOTAI_SDK_AUDIO_AMP_ENABLE_PIN)
    if (enabled) {
#if defined(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN)
        err = bk_ops_ensure_shared_rail(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN);
#endif
    }
    if (err == XIAOTAI_OK) {
        const uint32_t val = (enabled != (XIAOTAI_SDK_AUDIO_AMP_ENABLE_ACTIVE_LOW != 0)) ? 1U : 0U;
        err = (xiaotai_err_t)s_audio_out.gpio->write(s_audio_out.amp_enable, val, 50U);
        if (err == XIAOTAI_OK && enabled) xiaotai_delay_ms(20U);
    }
#endif
    if (err == XIAOTAI_OK) s_audio_out.enabled = enabled;
    return err;
}

static xiaotai_err_t audio_out_open(void *self)
{
    (void)self;
    if (s_audio_out.stream) return XIAOTAI_OK;
    const xiaotai_stream_ops_t *pcm =
        (const xiaotai_stream_ops_t *)bk_ops_query(XIAOTAI_CHIP_PCM, sizeof(*pcm));
    if (!pcm || !pcm->open || !pcm->submit || !pcm->wait || !pcm->close) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    const xiaotai_err_t aerr = bk_ops_amp_init_pins();
    if (aerr != XIAOTAI_OK) return aerr;
    const xiaotai_err_t rerr = aec_ref_prepare();
    if (rerr != XIAOTAI_OK) return rerr;

    const xiaotai_stream_config_t cfg = {
        .struct_size = sizeof(cfg),
        .endpoint = 0U,
        .mode = XIAOTAI_PCM_PLAYBACK,
        .format = XIAOTAI_FORMAT_S16LE,
        .rate_hz = BK_AUDIO_RATE_HZ,
        .channels = 1U,
    };
    uint32_t align = 0U;
    xiaotai_stream_t *stream = NULL;
    const xiaotai_err_t err = pcm->open(&cfg, &stream, &align);
    if (err != XIAOTAI_OK) {
        aec_ref_clear_and_maybe_free(s_audio_in.stream == NULL);
        return err;
    }
    s_audio_out.pcm = pcm;
    s_audio_out.stream = stream;
    s_audio_out.enabled = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t audio_out_write(void *self, void *data, size_t size)
{
    (void)self;
    if (!data || size == 0U || (size & 1U) != 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!s_audio_out.stream || !s_audio_out.pcm) return XIAOTAI_ERR_INVALID_STATE;

    if (s_audio_out.muted || s_audio_out.volume == 0U) {
        memset(data, 0, size);
    } else if (s_audio_out.volume < 100U) {
        int16_t *samples = (int16_t *)data;
        const size_t n = size / sizeof(int16_t);
        const int32_t scale = (int32_t)s_audio_out.volume;
        for (size_t i = 0U; i < n; ++i) {
            samples[i] = (int16_t)(((int32_t)samples[i] * scale) / 100);
        }
    }

    const xiaotai_buffer_t info = {
        .struct_size = sizeof(info),
        .capacity = (uint32_t)size,
        .bytes = (uint32_t)size,
    };
    xiaotai_job_t *job = NULL;
    xiaotai_err_t err = s_audio_out.pcm->submit(s_audio_out.stream, (const uint8_t *)data,
                                                &info, NULL, NULL, 0U, &job);
    if (err != XIAOTAI_OK) {
        ++s_audio_out.stats.errors;
        return err;
    }
    xiaotai_err_t jres = XIAOTAI_OK;
    uint32_t produced = 0U;
    err = s_audio_out.pcm->wait(job, 1000U, &jres, &produced);
    if (err == XIAOTAI_OK) err = jres;
    if (err == XIAOTAI_OK) {
        aec_ref_push((const int16_t *)data, size / sizeof(int16_t));
    } else {
        ++s_audio_out.stats.errors;
    }
    return err;
}

static xiaotai_err_t audio_out_set_volume(void *self, uint8_t percent)
{
    (void)self;
    if (percent > 100U) return XIAOTAI_ERR_INVALID_ARG;
    s_audio_out.volume = percent;
    return XIAOTAI_OK;
}

static xiaotai_err_t audio_out_set_muted(void *self, bool muted)
{
    (void)self;
    s_audio_out.muted = muted;
    return XIAOTAI_OK;
}

static size_t audio_out_flush_frames(void *self)
{
    (void)self;
    return BK_AUDIO_BLOCK_FRAMES * 2U;
}

static xiaotai_err_t audio_out_close(void *self)
{
    (void)self;
    if (s_audio_out.enabled) (void)audio_out_set_enabled(self, false);
    if (!s_audio_out.stream || !s_audio_out.pcm) return XIAOTAI_OK;
    const xiaotai_err_t err = s_audio_out.pcm->close(s_audio_out.stream, 1000U);
    if (err == XIAOTAI_OK) {
        s_audio_out.stream = NULL;
        aec_ref_clear_and_maybe_free(s_audio_in.stream == NULL);
    }
    return err;
}

static void audio_out_stats(void *self, xiaotai_audio_stats_t *stats)
{
    (void)self;
    if (stats) *stats = s_audio_out.stats;
}

static const xiaotai_audio_output_t s_audio_output_part = {
    .desc = {
        .encoding = XIAOTAI_AUDIO_PCM16,
        .rate_hz = BK_AUDIO_RATE_HZ,
        .channels = 1U,
        .roles = {XIAOTAI_CHANNEL_MONO},
        .frame_ms = 0U,
    },
    .info = {
        .latency_ms = 40U,
        .enable_ms = 25U,
        .max_write_frames = BK_AUDIO_BLOCK_FRAMES * 2U,
        .volume_span_cdb = 4800U,
        .group = 0U,
        .flags = XIAOTAI_AUDIO_OUTPUT_PACED,
        .volume_max_percent = 100U,
    },
    .open = audio_out_open,
    .write = audio_out_write,
    .set_volume = audio_out_set_volume,
    .set_muted = audio_out_set_muted,
    .set_enabled = audio_out_set_enabled,
    .flush_frames = audio_out_flush_frames,
    .close = audio_out_close,
    .stats = audio_out_stats,
    .self = &s_audio_out,
};

const xiaotai_audio_input_t *bk_ops_audio_input(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_audio_input_part : NULL;
}

const xiaotai_audio_output_t *bk_ops_audio_output(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_audio_output_part : NULL;
}

#ifdef XIAOTAI_BEKEN_HAL_TEST
void bk_ops_audio_reset(void)
{
    (void)audio_in_close(NULL);
    (void)audio_out_close(NULL);
    aec_ref_clear_and_maybe_free(true);
    if (s_aec_ref.lock_ready) {
        xiaotai_mutex_deinit(&s_aec_ref.lock);
    }
    memset(&s_aec_ref, 0, sizeof(s_aec_ref));
#if defined(XIAOTAI_SDK_AUDIO_AMP_POWER_PIN) && defined(XIAOTAI_SDK_AUDIO_AMP_PLAY_PIN)
    bk_ops_close_gpio(s_audio_out.gpio, &s_audio_out.amp_play);
    bk_ops_close_gpio(s_audio_out.gpio, &s_audio_out.amp_power);
#elif defined(XIAOTAI_SDK_AUDIO_AMP_ENABLE_PIN)
    bk_ops_close_gpio(s_audio_out.gpio, &s_audio_out.amp_enable);
#endif
    xiaotai_mem_free(s_audio_in.stash);
    memset(&s_audio_in, 0, sizeof(s_audio_in));
    memset(&s_audio_out, 0, sizeof(s_audio_out));
    s_audio_out.volume = 100U;
}
#endif
