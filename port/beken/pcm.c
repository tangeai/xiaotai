// SPDX-License-Identifier: MIT
/* Beken BK7258 on-chip PCM stream channel (XIAOTAI_CHIP_PCM).
 *
 * Wraps Armino onboard ADC microphone capture (audio_record_*) and onboard DAC
 * speaker playback (audio_play_*) at 8 kHz or 16 kHz mono S16LE. */
#include "xiaotai/port/pcm.h"
#include "bk_internal.h"

#include <audio_play.h>
#include <audio_record.h>
#include <string.h>
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define BK_PCM_DEFAULT_FRAME_MS 20U

struct xiaotai_loan {
    struct xiaotai_stream *stream;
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
    uint8_t *capture_buf;
    bool closing;
    struct xiaotai_loan loan_slot;
    struct xiaotai_job job_slot;
};

static bool s_capture_open;
static bool s_playback_open;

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
        s->capture_buf = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_DMA, frame_bytes);
        if (!s->capture_buf) {
            xiaotai_mem_free(s);
            return XIAOTAI_ERR_NO_MEM;
        }
        audio_record_cfg_t rcfg = DEFAULT_AUDIO_RECORD_CONFIG();
        rcfg.sampRate = cfg->rate_hz;
        rcfg.frame_size = frame_samples;
        rcfg.pool_size = frame_bytes * 2U;
        s->record = audio_record_create(AUDIO_RECORD_ONBOARD_MIC, &rcfg);
        if (!s->record || audio_record_open(s->record) != BK_OK) {
            if (s->record) (void)audio_record_destroy(s->record);
            xiaotai_mem_free(s->capture_buf);
            xiaotai_mem_free(s);
            return XIAOTAI_FAIL;
        }
        s_capture_open = true;
    } else {
        audio_play_cfg_t pcfg = DEFAULT_AUDIO_PLAY_CONFIG();
        pcfg.sampRate = cfg->rate_hz;
        pcfg.frame_size = frame_samples;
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
    (void)timeout_ms;
    if (!stream || !loan || !data || !info) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (stream->mode != XIAOTAI_PCM_CAPTURE || stream->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (stream->loan_slot.active) return XIAOTAI_ERR_BUSY;

    const int n = audio_record_read_data(stream->record, (char *)stream->capture_buf, stream->frame_bytes);
    if (n <= 0) return XIAOTAI_ERR_TIMEOUT;

    stream->loan_slot = (struct xiaotai_loan){.stream = stream, .active = true};
    info->capacity = stream->frame_bytes;
    info->timestamp_us = (uint64_t)xiaotai_time_us();
    info->bytes = (uint32_t)n;
    info->stride = 0U;
    info->x = 0U;
    info->y = 0U;
    info->width = 0U;
    info->height = 0U;
    *data = stream->capture_buf;
    *loan = &stream->loan_slot;
    return XIAOTAI_OK;
}

static xiaotai_err_t pcm_release(xiaotai_loan_t *loan)
{
    if (!loan || !loan->stream) return XIAOTAI_ERR_INVALID_ARG;
    if (!loan->active) return XIAOTAI_ERR_INVALID_STATE;
    loan->active = false;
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
    if (stream->mode != XIAOTAI_PCM_PLAYBACK || stream->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (stream->job_slot.active) return XIAOTAI_ERR_BUSY;
    const uint32_t frame_unit = stream->channels * sizeof(int16_t);
    if (info->bytes == 0U || (info->bytes % frame_unit) != 0U ||
        info->bytes > info->capacity || info->capacity > BK_PCM_LIMIT_BYTES) {
        return XIAOTAI_ERR_INVALID_SIZE;
    }

    const int n = audio_play_write_data(stream->play, (char *)input, info->bytes);
    stream->job_slot = (struct xiaotai_job){
        .stream = stream,
        .result = (n == (int)info->bytes) ? XIAOTAI_OK : XIAOTAI_FAIL,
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
    (void)timeout_ms;
    if (!stream) return XIAOTAI_ERR_INVALID_ARG;
    stream->closing = true;
    if (stream->loan_slot.active || stream->job_slot.active) return XIAOTAI_ERR_BUSY;

    if (stream->record) {
        (void)audio_record_control(stream->record, AUDIO_RECORD_ABORT_READ);
        (void)audio_record_destroy(stream->record);
        s_capture_open = false;
    }
    if (stream->play) {
        (void)audio_play_control(stream->play, AUDIO_PLAY_ABORT_WRITE);
        (void)audio_play_destroy(stream->play);
        s_playback_open = false;
    }
    xiaotai_mem_free(stream->capture_buf);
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
