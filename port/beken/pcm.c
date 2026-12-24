// SPDX-License-Identifier: MIT
/* Beken BK7258 on-chip PCM stream channel (XIAOTAI_CHIP_PCM).
 *
 * Wraps Armino onboard ADC microphone capture (audio_record_*) and onboard DAC
 * speaker playback (audio_play_*) at 8 kHz or 16 kHz mono S16LE.
 *
 * Concurrency & shutdown safety (per bk_avdk_smp 398cab28 onboard_mic_record.c:678,809
 * and ring_buffer.c:86-112):
 *   - audio_record_read_data() blocks inside rb_read() without a timeout parameter,
 *     so capture runs a dedicated pump task filling a bounded ring of DMA slots and
 *     pcm_acquire() honors timeout_ms via xiaotai_queue_receive().
 *   - audio_record_close()/destroy() calls rb_destroy() which frees the ringbuffer
 *     and deletes its semaphores immediately. Therefore pcm_close() MUST:
 *       1) set stream->closing = true,
 *       2) wait (bounded by timeout_ms) until pcm_capture_worker fully exits,
 *       3) ONLY AFTER worker exit call audio_record_destroy() (which calls close).
 *     If the worker has not exited before timeout_ms expires, pcm_close() returns
 *     XIAOTAI_ERR_TIMEOUT without tearing down the live handle (preventing UAF). */
#include "xiaotai/port/pcm.h"
#include "bk_internal.h"

#include <audio_play.h>
#include <audio_record.h>
#include <stdatomic.h>
#include <string.h>
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define BK_PCM_DEFAULT_FRAME_MS 20U
#define BK_PCM_RING_SLOTS 3U
#define BK_PCM_CAP_STACK 3072U
#define BK_PCM_CAP_PRIO 5U

typedef struct {
    uint8_t *data;
    uint32_t bytes;
    uint64_t timestamp_us;
} pcm_slot_t;

struct xiaotai_loan {
    struct xiaotai_stream *stream;
    uint32_t slot_idx;
    bool active;
};

struct xiaotai_job {
    struct xiaotai_stream *stream;
    xiaotai_err_t result;
    bool active;
};

struct xiaotai_stream {
    uint32_t mode;
    uint32_t rate_hz;
    uint32_t channels;
    uint32_t frame_bytes;
    audio_record_t *record;
    audio_play_t *play;
    pcm_slot_t slots[BK_PCM_RING_SLOTS];
    xiaotai_queue_t free_slots;
    xiaotai_queue_t ready_slots;
    xiaotai_signal_t cap_exited;
    xiaotai_task_t cap_task;
    atomic_bool cap_running;
    atomic_bool closing;
    struct xiaotai_loan loan_slot;
    struct xiaotai_job job_slot;
};

static bool s_capture_open;
static bool s_playback_open;

static void pcm_capture_worker(void *arg)
{
    struct xiaotai_stream *s = (struct xiaotai_stream *)arg;
    while (!atomic_load_explicit(&s->closing, memory_order_acquire)) {
        uint32_t idx = 0U;
        if (!xiaotai_queue_receive(&s->free_slots, &idx, 0U)) {
            /* Ring full: drop oldest unread slot if available, else briefly wait. */
            if (!xiaotai_queue_receive(&s->ready_slots, &idx, 0U)) {
                if (!xiaotai_queue_receive(&s->free_slots, &idx, 5U)) continue;
            }
        }
        if (atomic_load_explicit(&s->closing, memory_order_acquire)) {
            (void)xiaotai_queue_send(&s->free_slots, &idx, 0U);
            break;
        }
        const int n =
            audio_record_read_data(s->record, (char *)s->slots[idx].data, s->frame_bytes);
        if (n <= 0 || atomic_load_explicit(&s->closing, memory_order_acquire)) {
            (void)xiaotai_queue_send(&s->free_slots, &idx, 0U);
            if (n <= 0 && !atomic_load_explicit(&s->closing, memory_order_acquire)) {
                xiaotai_delay_ms(5U);
            }
            continue;
        }
        s->slots[idx].bytes = (uint32_t)n <= s->frame_bytes ? (uint32_t)n : s->frame_bytes;
        s->slots[idx].timestamp_us = (uint64_t)xiaotai_time_us();
        if (!xiaotai_queue_send(&s->ready_slots, &idx, 0U)) {
            (void)xiaotai_queue_send(&s->free_slots, &idx, 0U);
        }
    }
    atomic_store_explicit(&s->cap_running, false, memory_order_release);
    xiaotai_signal_give(&s->cap_exited);
    xiaotai_task_exit();
}

static void free_capture_slots(struct xiaotai_stream *s)
{
    for (uint32_t i = 0U; i < BK_PCM_RING_SLOTS; ++i) {
        xiaotai_mem_free(s->slots[i].data);
        s->slots[i].data = NULL;
    }
}

static xiaotai_err_t pcm_open(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                              uint32_t *alignment)
{
    if (!cfg || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cfg->endpoint != 0U) return XIAOTAI_ERR_NOT_FOUND;
    if (cfg->mode != XIAOTAI_PCM_CAPTURE && cfg->mode != XIAOTAI_PCM_PLAYBACK) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    if (cfg->format != XIAOTAI_FORMAT_S16LE) return XIAOTAI_ERR_NOT_SUPPORTED;
    if ((cfg->rate_hz != 8000U && cfg->rate_hz != 16000U) || cfg->channels != 1U ||
        cfg->width != 0U || cfg->height != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (cfg->mode == XIAOTAI_PCM_CAPTURE && s_capture_open) return XIAOTAI_ERR_BUSY;
    if (cfg->mode == XIAOTAI_PCM_PLAYBACK && s_playback_open) return XIAOTAI_ERR_BUSY;

    struct xiaotai_stream *s =
        (struct xiaotai_stream *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*s));
    if (!s) return XIAOTAI_ERR_NO_MEM;

    const uint32_t frame_samples = (cfg->rate_hz * BK_PCM_DEFAULT_FRAME_MS) / 1000U;
    const uint32_t frame_bytes = frame_samples * cfg->channels * sizeof(int16_t);
    s->mode = cfg->mode;
    s->rate_hz = cfg->rate_hz;
    s->channels = cfg->channels;
    s->frame_bytes = frame_bytes;

    if (cfg->mode == XIAOTAI_PCM_CAPTURE) {
        for (uint32_t i = 0U; i < BK_PCM_RING_SLOTS; ++i) {
            s->slots[i].data = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_DMA, frame_bytes);
            if (!s->slots[i].data) {
                free_capture_slots(s);
                xiaotai_mem_free(s);
                return XIAOTAI_ERR_NO_MEM;
            }
        }
        if (xiaotai_queue_init(&s->free_slots, BK_PCM_RING_SLOTS, sizeof(uint32_t),
                               XIAOTAI_MEM_INTERNAL) != XIAOTAI_OK) {
            free_capture_slots(s);
            xiaotai_mem_free(s);
            return XIAOTAI_ERR_NO_MEM;
        }
        if (xiaotai_queue_init(&s->ready_slots, BK_PCM_RING_SLOTS, sizeof(uint32_t),
                               XIAOTAI_MEM_INTERNAL) != XIAOTAI_OK) {
            xiaotai_queue_deinit(&s->free_slots);
            free_capture_slots(s);
            xiaotai_mem_free(s);
            return XIAOTAI_ERR_NO_MEM;
        }
        if (xiaotai_signal_init(&s->cap_exited) != XIAOTAI_OK) {
            xiaotai_queue_deinit(&s->ready_slots);
            xiaotai_queue_deinit(&s->free_slots);
            free_capture_slots(s);
            xiaotai_mem_free(s);
            return XIAOTAI_ERR_NO_MEM;
        }
        for (uint32_t i = 0U; i < BK_PCM_RING_SLOTS; ++i) {
            (void)xiaotai_queue_send(&s->free_slots, &i, 0U);
        }

        audio_record_cfg_t rcfg = DEFAULT_AUDIO_RECORD_CONFIG();
        rcfg.sampRate = cfg->rate_hz;
        rcfg.frame_size = frame_bytes;
        rcfg.pool_size = frame_bytes * 2U;
        s->record = audio_record_create(AUDIO_RECORD_ONBOARD_MIC, &rcfg);
        if (!s->record || audio_record_open(s->record) != BK_OK) {
            if (s->record) (void)audio_record_destroy(s->record);
            xiaotai_signal_deinit(&s->cap_exited);
            xiaotai_queue_deinit(&s->ready_slots);
            xiaotai_queue_deinit(&s->free_slots);
            free_capture_slots(s);
            xiaotai_mem_free(s);
            return XIAOTAI_FAIL;
        }

        atomic_store_explicit(&s->closing, false, memory_order_relaxed);
        atomic_store_explicit(&s->cap_running, true, memory_order_release);
        const xiaotai_task_config_t tcfg = {
            .name = "bk_pcm_cap",
            .entry = pcm_capture_worker,
            .arg = s,
            .stack_bytes = BK_PCM_CAP_STACK,
            .stack = XIAOTAI_MEM_INTERNAL,
            .priority = BK_PCM_CAP_PRIO,
            .core = XIAOTAI_CORE_ANY,
        };
        if (xiaotai_task_create(&tcfg, &s->cap_task) != XIAOTAI_OK) {
            atomic_store_explicit(&s->cap_running, false, memory_order_release);
            (void)audio_record_destroy(s->record);
            xiaotai_signal_deinit(&s->cap_exited);
            xiaotai_queue_deinit(&s->ready_slots);
            xiaotai_queue_deinit(&s->free_slots);
            free_capture_slots(s);
            xiaotai_mem_free(s);
            return XIAOTAI_ERR_NO_MEM;
        }
        s_capture_open = true;
    } else {
        audio_play_cfg_t pcfg = DEFAULT_AUDIO_PLAY_CONFIG();
        pcfg.sampRate = cfg->rate_hz;
        pcfg.frame_size = frame_bytes;
        pcfg.pool_size = frame_bytes * 2U;
        s->play = audio_play_create(AUDIO_PLAY_ONBOARD_SPEAKER, &pcfg);
        if (!s->play || audio_play_open(s->play) != BK_OK) {
            if (s->play) (void)audio_play_destroy(s->play);
            xiaotai_mem_free(s);
            return XIAOTAI_FAIL;
        }
        s_playback_open = true;
    }

    *alignment = 4U;
    *out = s;
    return XIAOTAI_OK;
}

static xiaotai_err_t pcm_acquire(xiaotai_stream_t *stream, xiaotai_loan_t **loan,
                                 const uint8_t **data, xiaotai_buffer_t *info, uint32_t timeout_ms)
{
    if (!stream || !loan || !data || !info) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (stream->mode != XIAOTAI_PCM_CAPTURE ||
        atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (stream->loan_slot.active) return XIAOTAI_ERR_BUSY;

    uint32_t idx = 0U;
    if (!xiaotai_queue_receive(&stream->ready_slots, &idx, timeout_ms)) {
        return XIAOTAI_ERR_TIMEOUT;
    }
    if (atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        (void)xiaotai_queue_send(&stream->free_slots, &idx, 0U);
        return XIAOTAI_ERR_INVALID_STATE;
    }

    stream->loan_slot = (struct xiaotai_loan){
        .stream = stream,
        .slot_idx = idx,
        .active = true,
    };
    info->capacity = stream->frame_bytes;
    info->timestamp_us = stream->slots[idx].timestamp_us;
    info->bytes = stream->slots[idx].bytes;
    info->stride = 0U;
    info->x = 0U;
    info->y = 0U;
    info->width = 0U;
    info->height = 0U;
    *data = stream->slots[idx].data;
    *loan = &stream->loan_slot;
    return XIAOTAI_OK;
}

static xiaotai_err_t pcm_release(xiaotai_loan_t *loan)
{
    if (!loan || !loan->stream) return XIAOTAI_ERR_INVALID_ARG;
    if (!loan->active) return XIAOTAI_ERR_INVALID_STATE;
    const uint32_t idx = loan->slot_idx;
    struct xiaotai_stream *s = loan->stream;
    loan->active = false;
    (void)xiaotai_queue_send(&s->free_slots, &idx, 0U);
    return XIAOTAI_OK;
}

static xiaotai_err_t pcm_submit(xiaotai_stream_t *stream, const uint8_t *input,
                                const xiaotai_buffer_t *info, const uint8_t *reference,
                                uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    if (!stream || !input || !info || !job || reference != NULL || output != NULL || capacity != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (stream->mode != XIAOTAI_PCM_PLAYBACK ||
        atomic_load_explicit(&stream->closing, memory_order_acquire)) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (stream->job_slot.active) return XIAOTAI_ERR_BUSY;
    const uint32_t frame_unit = stream->channels * sizeof(int16_t);
    if (info->bytes == 0U || (info->bytes % frame_unit) != 0U ||
        info->bytes > info->capacity || info->capacity > BK_PCM_LIMIT_BYTES) {
        return XIAOTAI_ERR_INVALID_SIZE;
    }

    const bk_err_t wrc = audio_play_write_data(stream->play, (char *)input, info->bytes);
    stream->job_slot = (struct xiaotai_job){
        .stream = stream,
        .result = (wrc == BK_OK || wrc == (bk_err_t)info->bytes) ? XIAOTAI_OK : XIAOTAI_FAIL,
        .active = true,
    };
    *job = &stream->job_slot;
    return XIAOTAI_OK;
}

static xiaotai_err_t pcm_wait(xiaotai_job_t *job, uint32_t timeout_ms,
                              xiaotai_err_t *result, uint32_t *produced)
{
    (void)timeout_ms;
    if (!job || !job->stream || !result || !produced) return XIAOTAI_ERR_INVALID_ARG;
    if (!job->active) return XIAOTAI_ERR_INVALID_STATE;
    *result = job->result;
    *produced = 0U;
    job->active = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t pcm_cancel(xiaotai_job_t *job, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (!job || !job->stream) return XIAOTAI_ERR_INVALID_ARG;
    if (!job->active) return XIAOTAI_ERR_INVALID_STATE;
    job->active = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t pcm_close(xiaotai_stream_t *stream, uint32_t timeout_ms)
{
    if (!stream) return XIAOTAI_ERR_INVALID_ARG;
    if (stream->loan_slot.active || stream->job_slot.active) return XIAOTAI_ERR_BUSY;
    atomic_store_explicit(&stream->closing, true, memory_order_release);

    if (stream->record) {
        /* 1. Wait for capture worker to fully exit BEFORE calling audio_record_destroy(),
         *    honoring timeout_ms strictly. Closing early would destroy the SDK ringbuffer
         *    while audio_record_read_data() is still running (UAF). */
        if (atomic_load_explicit(&stream->cap_running, memory_order_acquire)) {
            const int64_t start_us = xiaotai_time_us();
            while (atomic_load_explicit(&stream->cap_running, memory_order_acquire)) {
                uint32_t wait_ms = timeout_ms;
                if (timeout_ms != XIAOTAI_WAIT_FOREVER) {
                    const int64_t elapsed = (xiaotai_time_us() - start_us) / 1000;
                    if (elapsed >= (int64_t)timeout_ms) return XIAOTAI_ERR_TIMEOUT;
                    wait_ms = timeout_ms - (uint32_t)elapsed;
                }
                if (!xiaotai_signal_take(&stream->cap_exited, wait_ms) &&
                    atomic_load_explicit(&stream->cap_running, memory_order_acquire)) {
                    return XIAOTAI_ERR_TIMEOUT;
                }
            }
        }
        /* 2. Worker has exited: safe to destroy (audio_record_destroy calls close internally). */
        (void)audio_record_destroy(stream->record);
        stream->record = NULL;
        xiaotai_signal_deinit(&stream->cap_exited);
        xiaotai_queue_deinit(&stream->ready_slots);
        xiaotai_queue_deinit(&stream->free_slots);
        free_capture_slots(stream);
        s_capture_open = false;
    }
    if (stream->play) {
        (void)audio_play_destroy(stream->play);
        stream->play = NULL;
        s_playback_open = false;
    }
    xiaotai_mem_free(stream);
    return XIAOTAI_OK;
}

const xiaotai_stream_ops_t bk_pcm_ops = {
    .open = pcm_open,
    .acquire = pcm_acquire,
    .release = pcm_release,
    .submit = pcm_submit,
    .wait = pcm_wait,
    .cancel = pcm_cancel,
    .close = pcm_close,
};
