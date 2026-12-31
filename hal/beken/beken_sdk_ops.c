// SPDX-License-Identifier: MIT
/* Beken BK7258 L5 board_ops adapter (xiaotai_beken_sdk_ops).
 *
 * Strictly pure C11 over L7 unified chip interfaces (xiaotai/port/), L6
 * cross-chip drivers (hal/drivers/st7789, hal/drivers/ft6336), and thin L7
 * hooks (beken_hooks.h). Driven exclusively by generated xiaotai_sdk_managed.h;
 * zero vendor SDK/RTOS headers and zero hardcoded product/interaction names. */
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "beken_hooks.h"
#include "dual_eye_split.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/spi.h"
#include "xiaotai_sdk_managed.h"

#if defined(XIAOTAI_SDK_DISPLAY_SPI_ID)
#include "st7789.h"
#endif

#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)
#include "ft6336.h"
#endif

/* ------------------------------------------------------ port cap helpers */

#ifdef XIAOTAI_BEKEN_HAL_TEST
static int64_t (*s_test_time_us_fn)(void);

void xiaotai_beken_sdk_ops_test_set_time_fn(int64_t (*fn)(void))
{
    s_test_time_us_fn = fn;
}

static int64_t beken_now_us(void)
{
    return s_test_time_us_fn ? s_test_time_us_fn() : xiaotai_time_us();
}
#else
static int64_t beken_now_us(void)
{
    return xiaotai_time_us();
}
#endif

static const void *query_ops(uint32_t cap_id, size_t min_size)
{
    const xiaotai_chip_cap_t *cap = xiaotai_beken_chip_query(cap_id);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != cap_id ||
        cap->major != 1U || !cap->ops || cap->ops_size < min_size) {
        return NULL;
    }
    return cap->ops;
}

static xiaotai_err_t open_gpio_out(const xiaotai_gpio_ops_t *gpio, int pin, bool high,
                                   xiaotai_gpio_t **out)
{
    if (!gpio || !gpio->open || !out || pin < 0) return XIAOTAI_ERR_INVALID_ARG;
    return gpio->open((uint32_t)pin, XIAOTAI_GPIO_OUTPUT, high ? 1U : 0U, 50U, out);
}

#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)
static xiaotai_err_t open_gpio_in(const xiaotai_gpio_ops_t *gpio, int pin,
                                  xiaotai_gpio_t **out)
{
    if (!gpio || !gpio->open || !out || pin < 0) return XIAOTAI_ERR_INVALID_ARG;
    return gpio->open((uint32_t)pin, XIAOTAI_GPIO_INPUT, 0U, 50U, out);
}
#endif

static void close_gpio(const xiaotai_gpio_ops_t *gpio, xiaotai_gpio_t **handle)
{
    if (gpio && gpio->close && handle && *handle) {
        (void)gpio->close(*handle);
        *handle = NULL;
    }
}

#if defined(XIAOTAI_SDK_DISPLAY_SHARED_POWER_PIN) || \
    defined(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN) || \
    defined(XIAOTAI_SDK_CAMERA_SHARED_POWER_PIN)
/* Shared peripheral power rail: opened once and kept asserted so audio, camera,
 * and display never cut power to another active peripheral sharing the rail. */
static struct {
    int pin;
    xiaotai_gpio_t *handle;
    const xiaotai_gpio_ops_t *gpio;
    bool ready;
} s_shared_rail = {.pin = -1};

static xiaotai_err_t ensure_shared_rail(int pin)
{
    if (pin < 0) return XIAOTAI_OK;
    if (s_shared_rail.ready && s_shared_rail.pin == pin) {
        return (xiaotai_err_t)s_shared_rail.gpio->write(s_shared_rail.handle, 1U, 50U);
    }
    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)query_ops(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    if (!gpio || !gpio->write) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_gpio_t *h = NULL;
    const xiaotai_err_t err = open_gpio_out(gpio, pin, true, &h);
    if (err != XIAOTAI_OK) return err;
    s_shared_rail.pin = pin;
    s_shared_rail.handle = h;
    s_shared_rail.gpio = gpio;
    s_shared_rail.ready = true;
    return XIAOTAI_OK;
}
#endif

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
        (const xiaotai_stream_ops_t *)query_ops(XIAOTAI_CHIP_PCM, sizeof(*pcm));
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

static xiaotai_err_t amp_init_pins(void)
{
    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)query_ops(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    if (!gpio || !gpio->open || !gpio->write || !gpio->close) return XIAOTAI_ERR_NOT_SUPPORTED;
    s_audio_out.gpio = gpio;

#if defined(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN)
    {
        const xiaotai_err_t rerr = ensure_shared_rail(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN);
        if (rerr != XIAOTAI_OK) return rerr;
    }
#endif

#if defined(XIAOTAI_SDK_AUDIO_AMP_POWER_PIN) && defined(XIAOTAI_SDK_AUDIO_AMP_PLAY_PIN)
    if (!s_audio_out.amp_play) {
        const bool play_idle = (XIAOTAI_SDK_AUDIO_AMP_PLAY_ACTIVE_LOW != 0);
        const xiaotai_err_t err = open_gpio_out(gpio, XIAOTAI_SDK_AUDIO_AMP_PLAY_PIN, play_idle,
                                                &s_audio_out.amp_play);
        if (err != XIAOTAI_OK) return err;
    }
    if (!s_audio_out.amp_power) {
        const xiaotai_err_t err = open_gpio_out(gpio, XIAOTAI_SDK_AUDIO_AMP_POWER_PIN, false,
                                                &s_audio_out.amp_power);
        if (err != XIAOTAI_OK) {
            close_gpio(gpio, &s_audio_out.amp_play);
            return err;
        }
    }
#elif defined(XIAOTAI_SDK_AUDIO_AMP_ENABLE_PIN)
    if (!s_audio_out.amp_enable) {
        const bool idle = (XIAOTAI_SDK_AUDIO_AMP_ENABLE_ACTIVE_LOW != 0);
        const xiaotai_err_t err = open_gpio_out(gpio, XIAOTAI_SDK_AUDIO_AMP_ENABLE_PIN, idle,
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
        err = ensure_shared_rail(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN);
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
        (const xiaotai_stream_ops_t *)query_ops(XIAOTAI_CHIP_PCM, sizeof(*pcm));
    if (!pcm || !pcm->open || !pcm->submit || !pcm->wait || !pcm->close) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    const xiaotai_err_t aerr = amp_init_pins();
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

/* ---------------------------------------------------------------- display */

#if defined(XIAOTAI_SDK_DISPLAY_SPI_ID)

/* Single-panel ST7789 over L6 hal/drivers/st7789 (zero driver duplication). */
static struct {
    const xiaotai_gpio_ops_t *gpio;
    const xiaotai_spi_ops_t *spi;
    xiaotai_gpio_t *master_power;
    xiaotai_gpio_t *power;
    xiaotai_gpio_t *dc;
    xiaotai_gpio_t *reset;
    xiaotai_gpio_t *light;
    xiaotai_spi_t *bus;
    st7789_t panel;
    bool open;
} s_disp_st7789;

static void st7789_release_hw(void)
{
    if (s_disp_st7789.bus && s_disp_st7789.spi && s_disp_st7789.spi->close) {
        (void)s_disp_st7789.spi->close(s_disp_st7789.bus);
        s_disp_st7789.bus = NULL;
    }
    close_gpio(s_disp_st7789.gpio, &s_disp_st7789.light);
    close_gpio(s_disp_st7789.gpio, &s_disp_st7789.reset);
    close_gpio(s_disp_st7789.gpio, &s_disp_st7789.dc);
    close_gpio(s_disp_st7789.gpio, &s_disp_st7789.power);
    close_gpio(s_disp_st7789.gpio, &s_disp_st7789.master_power);
}

static xiaotai_err_t disp_st7789_open(void *self, xiaotai_display_handles_t *handles)
{
    (void)self;
    if (handles) memset(handles, 0, sizeof(*handles));
    if (s_disp_st7789.open) return XIAOTAI_OK;

    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)query_ops(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    const xiaotai_spi_ops_t *spi =
        (const xiaotai_spi_ops_t *)query_ops(XIAOTAI_CHIP_SPI, sizeof(*spi));
    if (!gpio || !spi || !spi->open || !spi->close) return XIAOTAI_ERR_NOT_SUPPORTED;
    s_disp_st7789.gpio = gpio;
    s_disp_st7789.spi = spi;

    xiaotai_err_t err = XIAOTAI_OK;
    const bool bl_off_high = (XIAOTAI_SDK_DISPLAY_BACKLIGHT_ACTIVE_LOW != 0);
#if defined(XIAOTAI_SDK_DISPLAY_MASTER_POWER_PIN)
    err = open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_MASTER_POWER_PIN, true,
                        &s_disp_st7789.master_power);
#endif
#if defined(XIAOTAI_SDK_DISPLAY_POWER_PIN)
    if (err == XIAOTAI_OK) {
        err = open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_POWER_PIN, true, &s_disp_st7789.power);
    }
#endif
    if (err == XIAOTAI_OK) {
        /* Open SPI controller before DC/RESET pins so controller pin muxing
         * cannot disturb panel control GPIOs. */
        err = spi->open((uint32_t)XIAOTAI_SDK_DISPLAY_SPI_ID,
                        (uint32_t)XIAOTAI_SDK_DISPLAY_CS_PIN,
                        0U, 40000000U, &s_disp_st7789.bus);
    }
    if (err == XIAOTAI_OK) {
        err = open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_BACKLIGHT_PIN, bl_off_high,
                            &s_disp_st7789.light);
    }
    if (err == XIAOTAI_OK) {
        err = open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_DC_PIN, false, &s_disp_st7789.dc);
    }
    if (err == XIAOTAI_OK) {
        err = open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_RESET_PIN, true, &s_disp_st7789.reset);
    }
    if (err == XIAOTAI_OK) {
        const bool swap_xy = (XIAOTAI_SDK_DISPLAY_SWAP_XY != 0);
        const st7789_config_t pcfg = {
            .dc = s_disp_st7789.dc,
            .reset = s_disp_st7789.reset,
            .light = s_disp_st7789.light,
            .pwm = NULL,
            .active_low = bl_off_high,
            .invert = (XIAOTAI_SDK_DISPLAY_INVERT != 0),
            .bgr = false,
            .swap_xy = swap_xy,
            .mirror_x = (XIAOTAI_SDK_DISPLAY_MIRROR_X != 0),
            .mirror_y = (XIAOTAI_SDK_DISPLAY_MIRROR_Y != 0),
            .width = swap_xy ? (uint32_t)XIAOTAI_SDK_DISPLAY_HEIGHT
                             : (uint32_t)XIAOTAI_SDK_DISPLAY_WIDTH,
            .height = swap_xy ? (uint32_t)XIAOTAI_SDK_DISPLAY_WIDTH
                              : (uint32_t)XIAOTAI_SDK_DISPLAY_HEIGHT,
            .col = 0U,
            .row = 0U,
        };
        memset(&s_disp_st7789.panel, 0, sizeof(s_disp_st7789.panel));
        err = (xiaotai_err_t)st7789_driver.open(&s_disp_st7789.panel, xiaotai_beken_chip_query,
                                                s_disp_st7789.bus, &pcfg, 2000U);
    }
    if (err != XIAOTAI_OK) {
        (void)st7789_close(&s_disp_st7789.panel, 500U);
        st7789_release_hw();
        return err;
    }
    s_disp_st7789.open = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_st7789_set_backlight(void *self, uint8_t percent)
{
    (void)self;
    if (!s_disp_st7789.open) return XIAOTAI_ERR_INVALID_STATE;
    if (percent > 100U) return XIAOTAI_ERR_INVALID_ARG;
    const bool bl_off_high = (XIAOTAI_SDK_DISPLAY_BACKLIGHT_ACTIVE_LOW != 0);
    if (percent > 0U) {
        /* st7789_frame_ready() is a one-shot latch that returns early once
         * frame_ready is true; always drive the backlight GPIO explicitly so
         * off -> on transitions reliably re-enable illumination. */
        const xiaotai_err_t err = (xiaotai_err_t)st7789_frame_ready(&s_disp_st7789.panel, 500U);
        if (err != XIAOTAI_OK) return err;
        return (xiaotai_err_t)s_disp_st7789.gpio->write(s_disp_st7789.light,
                                                        bl_off_high ? 0U : 1U, 50U);
    }
    return (xiaotai_err_t)s_disp_st7789.gpio->write(s_disp_st7789.light,
                                                    bl_off_high ? 1U : 0U, 50U);
}

static xiaotai_err_t disp_st7789_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    (void)self;
    if (!s_disp_st7789.open) return XIAOTAI_ERR_INVALID_STATE;
    if (!area || !pixels || area->width == 0U || area->height == 0U ||
        area->x >= (uint16_t)XIAOTAI_SDK_DISPLAY_WIDTH ||
        area->y >= (uint16_t)XIAOTAI_SDK_DISPLAY_HEIGHT ||
        area->width > (uint16_t)XIAOTAI_SDK_DISPLAY_WIDTH - area->x ||
        area->height > (uint16_t)XIAOTAI_SDK_DISPLAY_HEIGHT - area->y) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const size_t bytes = (size_t)area->width * (size_t)area->height * 2U;
    return (xiaotai_err_t)st7789_write(&s_disp_st7789.panel, area->x, area->y,
                                       area->width, area->height,
                                       (const uint8_t *)pixels, bytes, 2000U);
}

static const xiaotai_display_t s_display_part = {
    .desc = {
        .width = XIAOTAI_SDK_DISPLAY_WIDTH,
        .height = XIAOTAI_SDK_DISPLAY_HEIGHT,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .touch = false,
        .round = false,
        .render = XIAOTAI_RENDER_PARTIAL,
        .rotation = 0U,
        .buffers = 0U,
        .buffer_align = 4U,
        .transfer_pixels = (uint32_t)XIAOTAI_SDK_DISPLAY_WIDTH * 24U,
        .flags = XIAOTAI_DISPLAY_SWAP_BYTES,
    },
    .open = disp_st7789_open,
    .set_backlight = disp_st7789_set_backlight,
    .present = disp_st7789_present,
    .read_touch = NULL,
    .self = &s_disp_st7789,
};

#elif defined(XIAOTAI_SDK_DISPLAY_LEFT_BUS) && defined(XIAOTAI_SDK_DISPLAY_RIGHT_BUS)

/* SDK-managed dual-eye display (FR-HAL-05): single logical (2*panel_w) x panel_h
 * RGB565 surface split transparently across left (endpoint 0) and right (endpoint 1). */
static struct {
    const xiaotai_gpio_ops_t *gpio;
    const xiaotai_stream_ops_t *disp;
    xiaotai_gpio_t *backlight;
    xiaotai_stream_t *left;
    xiaotai_stream_t *right;
    bool open;
} s_disp_dual;

static xiaotai_err_t disp_dual_open(void *self, xiaotai_display_handles_t *handles)
{
    (void)self;
    if (handles) memset(handles, 0, sizeof(*handles));
    if (s_disp_dual.open) return XIAOTAI_OK;

    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)query_ops(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    const xiaotai_stream_ops_t *disp =
        (const xiaotai_stream_ops_t *)query_ops(XIAOTAI_CHIP_DISPLAY, sizeof(*disp));
    if (!gpio || !gpio->write || !disp || !disp->open || !disp->submit || !disp->wait || !disp->close) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    s_disp_dual.gpio = gpio;
    s_disp_dual.disp = disp;

    xiaotai_err_t err = XIAOTAI_OK;
#if defined(XIAOTAI_SDK_DISPLAY_SHARED_POWER_PIN)
    err = ensure_shared_rail(XIAOTAI_SDK_DISPLAY_SHARED_POWER_PIN);
#endif
    const bool bl_off_high = (XIAOTAI_SDK_DISPLAY_BACKLIGHT_ACTIVE_LOW != 0);
    if (err == XIAOTAI_OK) {
        err = open_gpio_out(gpio, XIAOTAI_SDK_DISPLAY_BACKLIGHT_PIN, bl_off_high,
                            &s_disp_dual.backlight);
    }
    if (err == XIAOTAI_OK) {
        xiaotai_delay_ms(20U);
        err = xiaotai_beken_dual_eye_panel_init(
            (uint32_t)XIAOTAI_SDK_DISPLAY_LEFT_BUS,
            XIAOTAI_SDK_DISPLAY_LEFT_RESET_PIN,
            XIAOTAI_SDK_DISPLAY_LEFT_DC_PIN,
            (uint32_t)XIAOTAI_SDK_DISPLAY_RIGHT_BUS,
            XIAOTAI_SDK_DISPLAY_RIGHT_RESET_PIN,
            XIAOTAI_SDK_DISPLAY_RIGHT_DC_PIN);
    }

    uint32_t align = 0U;
    if (err == XIAOTAI_OK) {
        const xiaotai_stream_config_t lcfg = {
            .struct_size = sizeof(lcfg),
            .endpoint = 0U,
            .mode = XIAOTAI_DISPLAY_REGION,
            .format = XIAOTAI_FORMAT_RGB565LE,
            .width = XIAOTAI_SDK_DISPLAY_PANEL_WIDTH,
            .height = XIAOTAI_SDK_DISPLAY_PANEL_HEIGHT,
        };
        err = disp->open(&lcfg, &s_disp_dual.left, &align);
    }
    if (err == XIAOTAI_OK) {
        const xiaotai_stream_config_t rcfg = {
            .struct_size = sizeof(rcfg),
            .endpoint = 1U,
            .mode = XIAOTAI_DISPLAY_REGION,
            .format = XIAOTAI_FORMAT_RGB565LE,
            .width = XIAOTAI_SDK_DISPLAY_PANEL_WIDTH,
            .height = XIAOTAI_SDK_DISPLAY_PANEL_HEIGHT,
        };
        err = disp->open(&rcfg, &s_disp_dual.right, &align);
    }
    if (err != XIAOTAI_OK) {
        if (s_disp_dual.right) {
            (void)disp->close(s_disp_dual.right, 500U);
            s_disp_dual.right = NULL;
        }
        if (s_disp_dual.left) {
            (void)disp->close(s_disp_dual.left, 500U);
            s_disp_dual.left = NULL;
        }
        close_gpio(gpio, &s_disp_dual.backlight);
        return err;
    }
    s_disp_dual.open = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_dual_set_backlight(void *self, uint8_t percent)
{
    (void)self;
    if (!s_disp_dual.open) return XIAOTAI_ERR_INVALID_STATE;
    if (percent > 100U) return XIAOTAI_ERR_INVALID_ARG;
    const bool on = (percent > 0U);
    const bool high = (on != (XIAOTAI_SDK_DISPLAY_BACKLIGHT_ACTIVE_LOW != 0));
    return (xiaotai_err_t)s_disp_dual.gpio->write(s_disp_dual.backlight, high ? 1U : 0U, 50U);
}

static xiaotai_err_t disp_dual_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    (void)self;
    if (!s_disp_dual.open) return XIAOTAI_ERR_INVALID_STATE;
    if (!area || !pixels) return XIAOTAI_ERR_INVALID_ARG;

    xiaotai_dual_eye_split_t split;
    const xiaotai_err_t serr = xiaotai_dual_eye_split_rect(
        XIAOTAI_SDK_DISPLAY_PANEL_WIDTH, XIAOTAI_SDK_DISPLAY_PANEL_HEIGHT, area, &split);
    if (serr != XIAOTAI_OK) return serr;

    const uint8_t *base = (const uint8_t *)pixels;
    xiaotai_job_t *ljob = NULL;
    xiaotai_job_t *rjob = NULL;
    xiaotai_err_t lerr = XIAOTAI_OK;
    xiaotai_err_t rerr = XIAOTAI_OK;

    if (split.left.active) {
        const uint32_t lbytes =
            (uint32_t)(split.left.height - 1U) * split.src_stride_bytes +
            (uint32_t)split.left.width * 2U;
        const xiaotai_buffer_t linfo = {
            .struct_size = sizeof(linfo),
            .capacity = lbytes,
            .bytes = lbytes,
            .stride = split.src_stride_bytes,
            .x = split.left.local_x,
            .y = split.left.local_y,
            .width = split.left.width,
            .height = split.left.height,
        };
        lerr = s_disp_dual.disp->submit(s_disp_dual.left,
                                        base + split.left.src_x_offset_px * 2U,
                                        &linfo, NULL, NULL, 0U, &ljob);
    }

    if (split.right.active) {
        const uint32_t rbytes =
            (uint32_t)(split.right.height - 1U) * split.src_stride_bytes +
            (uint32_t)split.right.width * 2U;
        const xiaotai_buffer_t rinfo = {
            .struct_size = sizeof(rinfo),
            .capacity = rbytes,
            .bytes = rbytes,
            .stride = split.src_stride_bytes,
            .x = split.right.local_x,
            .y = split.right.local_y,
            .width = split.right.width,
            .height = split.right.height,
        };
        rerr = s_disp_dual.disp->submit(s_disp_dual.right,
                                        base + split.right.src_x_offset_px * 2U,
                                        &rinfo, NULL, NULL, 0U, &rjob);
    }

    /* Always drain every accepted transfer, even if the sibling panel failed. */
    xiaotai_err_t lw_res = XIAOTAI_OK;
    xiaotai_err_t rw_res = XIAOTAI_OK;
    uint32_t produced = 0U;
    if (ljob) {
        const xiaotai_err_t w = s_disp_dual.disp->wait(ljob, 1000U, &lw_res, &produced);
        if (w != XIAOTAI_OK) lw_res = w;
    }
    if (rjob) {
        const xiaotai_err_t w = s_disp_dual.disp->wait(rjob, 1000U, &rw_res, &produced);
        if (w != XIAOTAI_OK) rw_res = w;
    }

    if (lerr != XIAOTAI_OK) return lerr;
    if (rerr != XIAOTAI_OK) return rerr;
    if (lw_res != XIAOTAI_OK) return lw_res;
    return rw_res;
}

static const xiaotai_display_t s_display_part = {
    .desc = {
        .width = XIAOTAI_SDK_DISPLAY_LOGICAL_WIDTH,
        .height = XIAOTAI_SDK_DISPLAY_LOGICAL_HEIGHT,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .touch = false,
        .round = false,
        .render = XIAOTAI_RENDER_PARTIAL,
        .rotation = 0U,
        .buffers = 0U,
        .buffer_align = 4U,
        .transfer_pixels = (uint32_t)XIAOTAI_SDK_DISPLAY_LOGICAL_WIDTH * 20U,
        .flags = XIAOTAI_DISPLAY_SWAP_BYTES,
    },
    .open = disp_dual_open,
    .set_backlight = disp_dual_set_backlight,
    .present = disp_dual_present,
    .read_touch = NULL,
    .self = &s_disp_dual,
};

#endif /* display driver */

/* ----------------------------------------------------- independent touch */

#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)

/* Independent FT6336 touch over L6 hal/drivers/ft6336 + shared I2C controller. */
static struct {
    const xiaotai_gpio_ops_t *gpio;
    const xiaotai_i2c_ops_t *i2c;
    xiaotai_gpio_t *reset;
    xiaotai_gpio_t *irq;
    xiaotai_i2c_t *bus;
    ft6336_t dev;
    bool open;
} s_touch_ft6336;

static uint32_t touch_i2c_controller_id(const char *bus_name)
{
    if (!bus_name) return 2U;
    if (strcmp(bus_name, "i2c0") == 0) return 0U;
    if (strcmp(bus_name, "i2c1") == 0) return 1U;
    return 2U; /* sim_i2c1 / sim_i2c0 default controller index on BK7258 */
}

static void touch_release_hw(void)
{
    if (s_touch_ft6336.bus && s_touch_ft6336.i2c && s_touch_ft6336.i2c->close) {
        (void)s_touch_ft6336.i2c->close(s_touch_ft6336.bus);
        s_touch_ft6336.bus = NULL;
    }
    close_gpio(s_touch_ft6336.gpio, &s_touch_ft6336.irq);
    close_gpio(s_touch_ft6336.gpio, &s_touch_ft6336.reset);
}

static xiaotai_err_t touch_ft6336_open(void *self)
{
    (void)self;
    if (s_touch_ft6336.open) return XIAOTAI_OK;

    const xiaotai_i2c_ops_t *i2c =
        (const xiaotai_i2c_ops_t *)query_ops(XIAOTAI_CHIP_I2C, sizeof(*i2c));
    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)query_ops(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    if (!i2c || !i2c->open || !i2c->close || !gpio) return XIAOTAI_ERR_NOT_SUPPORTED;
    s_touch_ft6336.i2c = i2c;
    s_touch_ft6336.gpio = gpio;

    xiaotai_err_t err = XIAOTAI_OK;
#if defined(XIAOTAI_SDK_TOUCH_RESET_PIN)
    if (XIAOTAI_SDK_TOUCH_RESET_PIN >= 0) {
        err = open_gpio_out(gpio, XIAOTAI_SDK_TOUCH_RESET_PIN, true, &s_touch_ft6336.reset);
    }
#endif
#if defined(XIAOTAI_SDK_TOUCH_INT_PIN)
    if (err == XIAOTAI_OK && XIAOTAI_SDK_TOUCH_INT_PIN >= 0) {
        err = open_gpio_in(gpio, XIAOTAI_SDK_TOUCH_INT_PIN, &s_touch_ft6336.irq);
    }
#endif
    if (err == XIAOTAI_OK) {
        err = i2c->open(touch_i2c_controller_id(XIAOTAI_SDK_TOUCH_I2C_BUS),
                        100000U, &s_touch_ft6336.bus);
    }
    if (err == XIAOTAI_OK) {
        const ft6336_config_t tcfg = {
            .reset = s_touch_ft6336.reset,
            .irq = s_touch_ft6336.irq,
            .address = (uint32_t)XIAOTAI_SDK_TOUCH_ADDRESS,
            .left = 0U,
            .top = 0U,
            .span_x = (uint32_t)XIAOTAI_SDK_TOUCH_NATIVE_WIDTH,
            .span_y = (uint32_t)XIAOTAI_SDK_TOUCH_NATIVE_HEIGHT,
            .width = (uint32_t)XIAOTAI_SDK_TOUCH_NATIVE_WIDTH,
            .height = (uint32_t)XIAOTAI_SDK_TOUCH_NATIVE_HEIGHT,
            .mirror_x = (XIAOTAI_SDK_TOUCH_MIRROR_X != 0),
            .mirror_y = (XIAOTAI_SDK_TOUCH_MIRROR_Y != 0),
            .swap_xy = (XIAOTAI_SDK_TOUCH_SWAP_XY != 0),
        };
        memset(&s_touch_ft6336.dev, 0, sizeof(s_touch_ft6336.dev));
        err = (xiaotai_err_t)ft6336_driver.open(&s_touch_ft6336.dev, xiaotai_beken_chip_query,
                                                s_touch_ft6336.bus, &tcfg, 1000U);
    }
    if (err != XIAOTAI_OK) {
        (void)ft6336_close(&s_touch_ft6336.dev, 500U);
        touch_release_hw();
        return err;
    }
    s_touch_ft6336.open = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t touch_ft6336_read(void *self, xiaotai_touch_point_t *points,
                                       size_t capacity, size_t *count)
{
    (void)self;
    if (!count || (capacity > 0U && !points)) return XIAOTAI_ERR_INVALID_ARG;
    *count = 0U;
    if (!s_touch_ft6336.open) return XIAOTAI_ERR_INVALID_STATE;

    ft6336_frame_t frame = {0};
    const xiaotai_err_t err = (xiaotai_err_t)ft6336_read(&s_touch_ft6336.dev, &frame, 100U);
    if (err != XIAOTAI_OK) return err;

    size_t out_n = 0U;
    for (uint32_t i = 0U; i < frame.count && out_n < capacity; ++i) {
        if (frame.points[i].event == FT6336_UP) continue;
        points[out_n++] = (xiaotai_touch_point_t){
            .x = (uint16_t)frame.points[i].x,
            .y = (uint16_t)frame.points[i].y,
        };
    }
    *count = out_n;
    return XIAOTAI_OK;
}

static xiaotai_err_t touch_ft6336_close(void *self)
{
    (void)self;
    if (!s_touch_ft6336.open) return XIAOTAI_OK;
    const xiaotai_err_t err = (xiaotai_err_t)ft6336_close(&s_touch_ft6336.dev, 500U);
    touch_release_hw();
    s_touch_ft6336.open = false;
    return err;
}

static const xiaotai_touch_t s_touch_part = {
    .desc = {
        .width = (XIAOTAI_SDK_TOUCH_SWAP_XY != 0) ? XIAOTAI_SDK_TOUCH_NATIVE_HEIGHT
                                                  : XIAOTAI_SDK_TOUCH_NATIVE_WIDTH,
        .height = (XIAOTAI_SDK_TOUCH_SWAP_XY != 0) ? XIAOTAI_SDK_TOUCH_NATIVE_WIDTH
                                                   : XIAOTAI_SDK_TOUCH_NATIVE_HEIGHT,
        .max_points = 2U,
    },
    .open = touch_ft6336_open,
    .read = touch_ft6336_read,
    .close = touch_ft6336_close,
    .self = &s_touch_ft6336,
};

#endif /* touch */

/* ----------------------------------------------------------- DVP camera */

#if defined(XIAOTAI_SDK_CAMERA_MCLK_PIN)

#define BK_CAMERA_MAX_DRAIN 8U

static struct {
    const xiaotai_stream_ops_t *cam;
    xiaotai_stream_t *stream;
    uint8_t *frame_buf;
    size_t frame_cap;
    bool borrowed;
    bool close_failed;
    const uint8_t *loan_data;
    size_t loan_size;
    uint16_t loan_width;
    uint16_t loan_height;
    uint16_t loan_rows;
    int64_t loan_captured_us;
    uint32_t loan_sequence;
    uint32_t format;
    uint32_t sequence;
    bool ts32_inited;
    uint32_t ts32_last;
    uint64_t ts32_high;
    bool ts_has_last;
    int64_t ts_last_out;
} s_camera;

static bool h264_annexb_is_keyframe(const uint8_t *data, size_t size)
{
    if (!data || size < 4U) return false;
    for (size_t i = 0U; i + 3U < size; ++i) {
        if (data[i] == 0x00U && data[i + 1U] == 0x00U) {
            size_t nal_idx = 0U;
            if (data[i + 2U] == 0x01U) {
                nal_idx = i + 3U;
            } else if (data[i + 2U] == 0x00U && i + 4U < size && data[i + 3U] == 0x01U) {
                nal_idx = i + 4U;
            }
            if (nal_idx > 0U && nal_idx < size) {
                const uint8_t nal_type = (uint8_t)(data[nal_idx] & 0x1FU);
                /* Strictly identify IDR slice (NAL type 5); SPS (type 7) alone is not a keyframe. */
                if (nal_type == 5U) return true;
            }
        }
    }
    return false;
}

static int64_t camera_extend_timestamp_us(uint64_t raw_ts)
{
    int64_t out = 0;
    if (raw_ts == 0ULL) {
        out = beken_now_us();
    } else if (raw_ts <= 0xFFFFFFFFULL) {
        const uint32_t raw32 = (uint32_t)raw_ts;
        if (!s_camera.ts32_inited) {
            const int64_t now_us = beken_now_us();
            uint64_t high = 0ULL;
            if (now_us > 0) {
                const uint64_t now = (uint64_t)now_us;
                const uint32_t now_lo = (uint32_t)now;
                high = now & ~0xFFFFFFFFULL;
                const uint32_t fwd = (uint32_t)(raw32 - now_lo);
                if (fwd < 0x80000000U) {
                    if (raw32 < now_lo) {
                        high += (1ULL << 32);
                    }
                } else if (raw32 > now_lo && high >= (1ULL << 32)) {
                    high -= (1ULL << 32);
                }
            }
            s_camera.ts32_inited = true;
            s_camera.ts32_last = raw32;
            s_camera.ts32_high = high;
        } else {
            const uint32_t fwd = (uint32_t)(raw32 - s_camera.ts32_last);
            if (fwd < 0x80000000U) {
                if (raw32 < s_camera.ts32_last) {
                    s_camera.ts32_high += (1ULL << 32);
                }
                s_camera.ts32_last = raw32;
            }
        }
        out = (int64_t)(s_camera.ts32_high | (uint64_t)s_camera.ts32_last);
    } else {
        out = (int64_t)raw_ts;
    }
    if (s_camera.ts_has_last && out < s_camera.ts_last_out) {
        out = s_camera.ts_last_out;
    }
    s_camera.ts_has_last = true;
    s_camera.ts_last_out = out;
    return out;
}

static xiaotai_err_t camera_set_power(void *self, bool enabled)
{
    (void)self;
#if defined(XIAOTAI_SDK_CAMERA_SHARED_POWER_PIN)
    if (enabled) {
        return ensure_shared_rail(XIAOTAI_SDK_CAMERA_SHARED_POWER_PIN);
    }
#else
    (void)enabled;
#endif
    return XIAOTAI_OK;
}

static xiaotai_err_t camera_close(void *self);

static xiaotai_err_t camera_open(void *self, const xiaotai_camera_mode_t *mode)
{
    (void)self;
    if (!mode || mode->width == 0U || mode->height == 0U) return XIAOTAI_ERR_INVALID_ARG;

    uint32_t port_fmt = 0U;
    switch (mode->format) {
    case XIAOTAI_CAMERA_H264: port_fmt = XIAOTAI_FORMAT_H264; break;
    case XIAOTAI_CAMERA_JPEG: port_fmt = XIAOTAI_FORMAT_JPEG; break;
    case XIAOTAI_CAMERA_YUV422: port_fmt = XIAOTAI_FORMAT_YUYV; break;
    default: return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    const xiaotai_stream_ops_t *cam =
        (const xiaotai_stream_ops_t *)query_ops(XIAOTAI_CHIP_CAMERA, sizeof(*cam));
    if (!cam || !cam->open || !cam->acquire || !cam->release || !cam->close) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    if (s_camera.stream) {
        if (!s_camera.close_failed || s_camera.borrowed) {
            XIAOTAI_LOGE("bk_cam", "camera_open rejected: stream already open (close_failed=%u borrowed=%u)",
                         (unsigned)s_camera.close_failed, (unsigned)s_camera.borrowed);
            return XIAOTAI_ERR_INVALID_STATE;
        }
        XIAOTAI_LOGW("bk_cam", "camera_open found stale close-failed stream; retrying close before reopen");
        const xiaotai_err_t close_err = camera_close(self);
        if (close_err != XIAOTAI_OK) {
            XIAOTAI_LOGE("bk_cam", "camera_open stale stream close retry failed: err=%d", (int)close_err);
            return close_err;
        }
    }
    const xiaotai_stream_config_t cfg = {
        .struct_size = sizeof(cfg),
        .endpoint = 0U,
        .mode = XIAOTAI_CAMERA_CAPTURE,
        .format = port_fmt,
        .width = mode->width,
        .height = mode->height,
    };
    uint32_t align = 0U;
    xiaotai_stream_t *stream = NULL;
    const xiaotai_err_t err = cam->open(&cfg, &stream, &align);
    if (err != XIAOTAI_OK) {
        XIAOTAI_LOGE("bk_cam", "camera_open failed: fmt=%u %ux%u err=%d",
                     (unsigned)mode->format, (unsigned)mode->width, (unsigned)mode->height, (int)err);
        return err;
    }
    s_camera.cam = cam;
    s_camera.stream = stream;
    s_camera.borrowed = false;
    s_camera.close_failed = false;
    s_camera.loan_data = NULL;
    s_camera.loan_size = 0U;
    s_camera.loan_width = 0U;
    s_camera.loan_height = 0U;
    s_camera.loan_rows = 0U;
    s_camera.loan_captured_us = 0;
    s_camera.loan_sequence = 0U;
    s_camera.format = mode->format;
    s_camera.sequence = 0U;
    s_camera.ts32_inited = false;
    s_camera.ts32_last = 0U;
    s_camera.ts32_high = 0ULL;
    s_camera.ts_has_last = false;
    s_camera.ts_last_out = 0;
    return XIAOTAI_OK;
}

static xiaotai_err_t camera_close(void *self)
{
    (void)self;
    if (!s_camera.stream) return XIAOTAI_OK;
    if (s_camera.borrowed) {
        XIAOTAI_LOGE("bk_cam", "camera_close rejected: frame still borrowed");
        return XIAOTAI_ERR_INVALID_STATE;
    }
    const xiaotai_err_t err = s_camera.cam->close(s_camera.stream, 2000U);
    if (err == XIAOTAI_OK) {
        s_camera.stream = NULL;
        s_camera.close_failed = false;
        xiaotai_mem_free(s_camera.frame_buf);
        s_camera.frame_buf = NULL;
        s_camera.frame_cap = 0U;
    } else {
        s_camera.close_failed = true;
        XIAOTAI_LOGE("bk_cam", "camera_close failed: err=%d", (int)err);
    }
    return err;
}

static xiaotai_err_t camera_borrow(void *self, xiaotai_camera_frame_t *frame)
{
    (void)self;
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    if (!s_camera.stream || s_camera.borrowed) return XIAOTAI_ERR_INVALID_STATE;

    bool have_frame = false;
    xiaotai_buffer_t latest_info = {.struct_size = sizeof(latest_info)};
    uint32_t skipped = 0U;

    const bool drain_to_latest = (s_camera.format != XIAOTAI_CAMERA_H264);

    /* Never drain/discard valid encoded H.264 frames: P-frames reference prior
     * encoded frames so skipping one breaks the decoder chain until the next IDR.
     * Non-H.264 modes (MJPEG/YUV) retain newest-frame draining while releasing
     * every discarded intermediate loan immediately. */
    for (uint32_t iter = 0U; iter < BK_CAMERA_MAX_DRAIN; ++iter) {
        xiaotai_loan_t *loan = NULL;
        const uint8_t *data = NULL;
        xiaotai_buffer_t info = {.struct_size = sizeof(info)};
        const xiaotai_err_t err = s_camera.cam->acquire(s_camera.stream, &loan, &data, &info, 0U);
        if (err == XIAOTAI_ERR_TIMEOUT) {
            break;
        }
        if (err != XIAOTAI_OK) {
            if (have_frame) break;
            return err;
        }
        if (!data || info.bytes == 0U) {
            (void)s_camera.cam->release(loan);
            ++skipped;
            continue;
        }
        if (info.bytes > s_camera.frame_cap) {
            uint8_t *grown = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, info.bytes);
            if (!grown) {
                (void)s_camera.cam->release(loan);
                if (have_frame) {
                    ++skipped;
                    break;
                }
                return XIAOTAI_ERR_NO_MEM;
            }
            xiaotai_mem_free(s_camera.frame_buf);
            s_camera.frame_buf = grown;
            s_camera.frame_cap = info.bytes;
        }
        if (have_frame) {
            ++skipped;
        }
        memcpy(s_camera.frame_buf, data, info.bytes);
        latest_info = info;
        have_frame = true;
        (void)s_camera.cam->release(loan);
        if (!drain_to_latest) {
            break;
        }
    }

    if (!have_frame) return XIAOTAI_ERR_NOT_FOUND;

    ++s_camera.sequence;
    const int64_t captured_us = camera_extend_timestamp_us(latest_info.timestamp_us);
    const uint16_t width = (uint16_t)latest_info.width;
    const uint16_t height = (uint16_t)latest_info.height;
    const uint16_t rows = (uint16_t)latest_info.height;

    s_camera.borrowed = true;
    s_camera.loan_data = s_camera.frame_buf;
    s_camera.loan_size = latest_info.bytes;
    s_camera.loan_width = width;
    s_camera.loan_height = height;
    s_camera.loan_rows = rows;
    s_camera.loan_captured_us = captured_us;
    s_camera.loan_sequence = s_camera.sequence;

    *frame = (xiaotai_camera_frame_t){
        .data = s_camera.frame_buf,
        .size = latest_info.bytes,
        .width = width,
        .height = height,
        .rows = rows,
        .format = s_camera.format,
        .captured_us = captured_us,
        .sequence = s_camera.sequence,
        .skipped = skipped,
        .key = (s_camera.format == XIAOTAI_CAMERA_H264)
                   ? h264_annexb_is_keyframe(s_camera.frame_buf, latest_info.bytes)
                   : false,
    };
    return XIAOTAI_OK;
}

static xiaotai_err_t camera_release(void *self, xiaotai_camera_frame_t *frame)
{
    (void)self;
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    if (!s_camera.stream || !s_camera.borrowed) return XIAOTAI_ERR_INVALID_STATE;
    if (frame->data != s_camera.loan_data ||
        frame->size != s_camera.loan_size ||
        frame->width != s_camera.loan_width ||
        frame->height != s_camera.loan_height ||
        frame->rows != s_camera.loan_rows ||
        frame->captured_us != s_camera.loan_captured_us ||
        frame->sequence != s_camera.loan_sequence) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    s_camera.borrowed = false;
    s_camera.loan_data = NULL;
    s_camera.loan_size = 0U;
    s_camera.loan_width = 0U;
    s_camera.loan_height = 0U;
    s_camera.loan_rows = 0U;
    s_camera.loan_captured_us = 0;
    s_camera.loan_sequence = 0U;
    frame->data = NULL;
    frame->size = 0U;
    return XIAOTAI_OK;
}

static xiaotai_err_t camera_request_keyframe(void *self)
{
    (void)self;
    if (!s_camera.stream) return XIAOTAI_ERR_INVALID_STATE;
    return xiaotai_beken_camera_request_keyframe(s_camera.stream);
}

#ifndef XIAOTAI_SDK_CAMERA_ROTATION
#define XIAOTAI_SDK_CAMERA_ROTATION 0
#endif
_Static_assert((XIAOTAI_SDK_CAMERA_ROTATION) >= 0 && (XIAOTAI_SDK_CAMERA_ROTATION) <= 3,
               "XIAOTAI_SDK_CAMERA_ROTATION must be in 0..3 quarter turns");

static const xiaotai_camera_t s_camera_part = {
    .desc = {
        .formats = XIAOTAI_CAMERA_H264 | XIAOTAI_CAMERA_JPEG | XIAOTAI_CAMERA_YUV422,
        .max_width = 640U,
        .max_height = 480U,
        .min_width = 320U,
        .min_height = 240U,
        .max_fps = 20U,
        .rotation = (uint8_t)(XIAOTAI_SDK_CAMERA_ROTATION),
        .row_align = 0U,
        .flags = 0U,
    },
    .prepare = NULL,
    .set_power = camera_set_power,
    .open = camera_open,
    .close = camera_close,
    .borrow = camera_borrow,
    .release = camera_release,
    .self = &s_camera,
    .request_keyframe = camera_request_keyframe,
};

#endif /* camera */

/* ----------------------------------------------------------- indicators */

#if defined(XIAOTAI_SDK_INDICATORS_RED_PIN) && defined(XIAOTAI_SDK_INDICATORS_GREEN_PIN)

static struct {
    const xiaotai_gpio_ops_t *gpio;
    xiaotai_gpio_t *red;
    xiaotai_gpio_t *green;
    bool ready;
} s_indicators;

static xiaotai_err_t indicators_init(void)
{
    if (s_indicators.ready) return XIAOTAI_OK;
    const xiaotai_gpio_ops_t *gpio =
        (const xiaotai_gpio_ops_t *)query_ops(XIAOTAI_CHIP_GPIO, sizeof(*gpio));
    if (!gpio || !gpio->open || !gpio->write || !gpio->close) return XIAOTAI_ERR_NOT_SUPPORTED;
    const bool idle_high = (XIAOTAI_SDK_INDICATORS_ACTIVE_LOW != 0);
    xiaotai_err_t err = open_gpio_out(gpio, XIAOTAI_SDK_INDICATORS_RED_PIN, idle_high, &s_indicators.red);
    if (err == XIAOTAI_OK) {
        err = open_gpio_out(gpio, XIAOTAI_SDK_INDICATORS_GREEN_PIN, idle_high, &s_indicators.green);
    }
    if (err != XIAOTAI_OK) {
        close_gpio(gpio, &s_indicators.red);
        close_gpio(gpio, &s_indicators.green);
        return err;
    }
    s_indicators.gpio = gpio;
    s_indicators.ready = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t indicators_set(void *self, uint8_t red, uint8_t green, uint8_t blue)
{
    (void)self;
    (void)blue;
    if (!s_indicators.ready) return XIAOTAI_ERR_INVALID_STATE;
    const bool alow = (XIAOTAI_SDK_INDICATORS_ACTIVE_LOW != 0);
    const uint32_t rval = ((red != 0U) != alow) ? 1U : 0U;
    const uint32_t gval = ((green != 0U) != alow) ? 1U : 0U;
    xiaotai_err_t err = (xiaotai_err_t)s_indicators.gpio->write(s_indicators.red, rval, 50U);
    if (err == XIAOTAI_OK) {
        err = (xiaotai_err_t)s_indicators.gpio->write(s_indicators.green, gval, 50U);
    }
    return err;
}

static const xiaotai_output_t s_indicator_part = {
    .desc = {
        .kind = XIAOTAI_OUTPUT_RGB_LIGHT,
        .role = "status",
        .pixels = 1U,
    },
    .set = indicators_set,
    .write = NULL,
    .self = &s_indicators,
};

#endif /* indicators */

/* ----------------------------------------------------- board_ops dispatch */

static xiaotai_err_t sdk_ops_init(void *ctx)
{
    (void)ctx;
    xiaotai_err_t err = amp_init_pins();
    if (err != XIAOTAI_OK) return err;
#if defined(XIAOTAI_SDK_INDICATORS_RED_PIN) && defined(XIAOTAI_SDK_INDICATORS_GREEN_PIN)
    err = indicators_init();
    if (err != XIAOTAI_OK) return err;
#endif
    return XIAOTAI_OK;
}

static const xiaotai_audio_input_t *sdk_audio_input(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_audio_input_part : NULL;
}

static const xiaotai_audio_output_t *sdk_audio_output(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_audio_output_part : NULL;
}

#if defined(XIAOTAI_SDK_DISPLAY_SPI_ID) || \
    (defined(XIAOTAI_SDK_DISPLAY_LEFT_BUS) && defined(XIAOTAI_SDK_DISPLAY_RIGHT_BUS))
static const xiaotai_display_t *sdk_display(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_display_part : NULL;
}
#endif

#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)
static const xiaotai_touch_t *sdk_touch(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_touch_part : NULL;
}
#endif

#if defined(XIAOTAI_SDK_CAMERA_MCLK_PIN)
static const xiaotai_camera_t *sdk_camera(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_camera_part : NULL;
}
#endif

#if defined(XIAOTAI_SDK_INDICATORS_RED_PIN) && defined(XIAOTAI_SDK_INDICATORS_GREEN_PIN)
static const xiaotai_output_t *sdk_output(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_indicator_part : NULL;
}
#endif

const xiaotai_board_ops_t xiaotai_beken_sdk_ops = {
    .init = sdk_ops_init,
    .audio_input = sdk_audio_input,
    .audio_output = sdk_audio_output,
#if defined(XIAOTAI_SDK_DISPLAY_SPI_ID) || \
    (defined(XIAOTAI_SDK_DISPLAY_LEFT_BUS) && defined(XIAOTAI_SDK_DISPLAY_RIGHT_BUS))
    .display = sdk_display,
#endif
#if defined(XIAOTAI_SDK_CAMERA_MCLK_PIN)
    .camera = sdk_camera,
#endif
#if defined(XIAOTAI_SDK_INDICATORS_RED_PIN) && defined(XIAOTAI_SDK_INDICATORS_GREEN_PIN)
    .output = sdk_output,
#endif
#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)
    .touch = sdk_touch,
#endif
};

#ifdef XIAOTAI_BEKEN_HAL_TEST
void xiaotai_beken_sdk_ops_test_reset(void)
{
    (void)audio_in_close(NULL);
    (void)audio_out_close(NULL);
    aec_ref_clear_and_maybe_free(true);
    if (s_aec_ref.lock_ready) {
        xiaotai_mutex_deinit(&s_aec_ref.lock);
    }
    memset(&s_aec_ref, 0, sizeof(s_aec_ref));
#if defined(XIAOTAI_SDK_AUDIO_AMP_POWER_PIN) && defined(XIAOTAI_SDK_AUDIO_AMP_PLAY_PIN)
    close_gpio(s_audio_out.gpio, &s_audio_out.amp_play);
    close_gpio(s_audio_out.gpio, &s_audio_out.amp_power);
#elif defined(XIAOTAI_SDK_AUDIO_AMP_ENABLE_PIN)
    close_gpio(s_audio_out.gpio, &s_audio_out.amp_enable);
#endif
    xiaotai_mem_free(s_audio_in.stash);
    memset(&s_audio_in, 0, sizeof(s_audio_in));
    memset(&s_audio_out, 0, sizeof(s_audio_out));
    s_audio_out.volume = 100U;

#if defined(XIAOTAI_SDK_DISPLAY_SPI_ID)
    if (s_disp_st7789.open) {
        (void)st7789_close(&s_disp_st7789.panel, 500U);
        st7789_release_hw();
    }
    memset(&s_disp_st7789, 0, sizeof(s_disp_st7789));
#elif defined(XIAOTAI_SDK_DISPLAY_LEFT_BUS) && defined(XIAOTAI_SDK_DISPLAY_RIGHT_BUS)
    if (s_disp_dual.open) {
        if (s_disp_dual.right) (void)s_disp_dual.disp->close(s_disp_dual.right, 500U);
        if (s_disp_dual.left) (void)s_disp_dual.disp->close(s_disp_dual.left, 500U);
        close_gpio(s_disp_dual.gpio, &s_disp_dual.backlight);
    }
    memset(&s_disp_dual, 0, sizeof(s_disp_dual));
#endif

#if defined(XIAOTAI_SDK_TOUCH_ADDRESS)
    (void)touch_ft6336_close(NULL);
    memset(&s_touch_ft6336, 0, sizeof(s_touch_ft6336));
#endif

#if defined(XIAOTAI_SDK_CAMERA_MCLK_PIN)
    s_camera.borrowed = false;
    (void)camera_close(NULL);
    xiaotai_mem_free(s_camera.frame_buf);
    memset(&s_camera, 0, sizeof(s_camera));
#endif

#if defined(XIAOTAI_SDK_INDICATORS_RED_PIN) && defined(XIAOTAI_SDK_INDICATORS_GREEN_PIN)
    close_gpio(s_indicators.gpio, &s_indicators.red);
    close_gpio(s_indicators.gpio, &s_indicators.green);
    memset(&s_indicators, 0, sizeof(s_indicators));
#endif

#if defined(XIAOTAI_SDK_DISPLAY_SHARED_POWER_PIN) || \
    defined(XIAOTAI_SDK_AUDIO_AMP_SHARED_POWER_PIN) || \
    defined(XIAOTAI_SDK_CAMERA_SHARED_POWER_PIN)
    close_gpio(s_shared_rail.gpio, &s_shared_rail.handle);
    memset(&s_shared_rail, 0, sizeof(s_shared_rail));
    s_shared_rail.pin = -1;
#endif
}
#endif
