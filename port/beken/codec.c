// SPDX-License-Identifier: MIT
/* Beken BK7258 audio processing codec channel (XIAOTAI_CHIP_CODEC).
 *
 * Exposes Armino's acoustic echo cancellation (XIAOTAI_CODEC_AEC) over
 * S16LE frames with matching playback reference (xiaotai/port/codec.h). */
#include "xiaotai/port/codec.h"
#include "bk_internal.h"

#include <modules/aec.h>
#include <stdint.h>
#include <string.h>
#include "xiaotai/port/mem.h"

#define BK_AEC_MAX_CHUNK_SAMPLES 320U
#define BK_AEC_REF_ACTIVE_PEAK 16U

/* BK-AVDK 398cab28, legacy aec.h (not aec_v3.h). Keep the SDK module
 * mask and output gain. With software reference jitter, leave headroom
 * for near speech between aec_demo.c (5/13) and the aec_algorithm.h
 * defaults (50/30). Delay is in samples and needs a paired PCM trace. */
#define BK_AEC_FLAGS 0x1fU
#define BK_AEC_MIC_DELAY_POINTS 211U
#define BK_AEC_EC_DEPTH 40U
#define BK_AEC_TX_RX_THR 20U
#define BK_AEC_TX_RX_FLR 6U
#define BK_AEC_REF_SCALE 0U
#define BK_AEC_VOL 14U
#define BK_AEC_NS_LEVEL 2U
#define BK_AEC_NS_PARA 1U
#define BK_AEC_DRC 0x15U

struct xiaotai_job {
    struct xiaotai_stream *stream;
    xiaotai_err_t result;
    uint32_t produced;
    bool active;
};

struct xiaotai_stream {
    uint32_t mode;
    uint32_t rate_hz;
    uint32_t channels;
    AECContext *aec;
    int16_t *mic_buf;
    int16_t *ref_buf;
    int16_t *out_buf;
    int16_t *fallback_buf;
    bool closing;
    struct xiaotai_job job_slot;
};

static bool aec_reference_active(const int16_t *ref, uint32_t samples)
{
    for (uint32_t i = 0U; i < samples; ++i) {
        const int32_t sample = (int32_t)ref[i];
        const uint32_t mag = (uint32_t)(sample < 0 ? -sample : sample);
        if (mag >= BK_AEC_REF_ACTIVE_PEAK) return true;
    }
    return false;
}

static xiaotai_err_t codec_open(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                                uint32_t *alignment)
{
    if (!cfg || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cfg->endpoint != 0U) return XIAOTAI_ERR_NOT_FOUND;
    if (cfg->mode != XIAOTAI_CODEC_AEC) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cfg->format != XIAOTAI_FORMAT_S16LE) return XIAOTAI_ERR_NOT_SUPPORTED;
    if ((cfg->rate_hz != 8000U && cfg->rate_hz != 16000U) || cfg->channels != 1U ||
        cfg->width != 0U || cfg->height != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }

    struct xiaotai_stream *s =
        (struct xiaotai_stream *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*s));
    if (!s) return XIAOTAI_ERR_NO_MEM;

    const uint32_t ctx_bytes = aec_size(1000U);
    if (ctx_bytes == 0U) {
        xiaotai_mem_free(s);
        return XIAOTAI_FAIL;
    }
    s->aec = (AECContext *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1U, ctx_bytes);
    if (!s->aec) {
        xiaotai_mem_free(s);
        return XIAOTAI_ERR_NO_MEM;
    }
    aec_init(s->aec, (int16_t)cfg->rate_hz);

#if UINTPTR_MAX <= UINT32_MAX
    {
        uint32_t addr = 0U;
        aec_ctrl(s->aec, AEC_CTRL_CMD_GET_TX_BUF, (uint32_t)(uintptr_t)&addr);
        s->mic_buf = (int16_t *)(uintptr_t)addr;
        addr = 0U;
        aec_ctrl(s->aec, AEC_CTRL_CMD_GET_RX_BUF, (uint32_t)(uintptr_t)&addr);
        s->ref_buf = (int16_t *)(uintptr_t)addr;
        addr = 0U;
        aec_ctrl(s->aec, AEC_CTRL_CMD_GET_OUT_BUF, (uint32_t)(uintptr_t)&addr);
        s->out_buf = (int16_t *)(uintptr_t)addr;
    }
#endif
    if (!s->mic_buf || !s->ref_buf || !s->out_buf) {
        s->fallback_buf = (int16_t *)xiaotai_mem_calloc(
            XIAOTAI_MEM_BULK, BK_AEC_MAX_CHUNK_SAMPLES * 3U, sizeof(int16_t));
        if (!s->fallback_buf) {
            xiaotai_mem_free(s->aec);
            xiaotai_mem_free(s);
            return XIAOTAI_ERR_NO_MEM;
        }
        s->mic_buf = s->fallback_buf;
        s->ref_buf = s->fallback_buf + BK_AEC_MAX_CHUNK_SAMPLES;
        s->out_buf = s->fallback_buf + BK_AEC_MAX_CHUNK_SAMPLES * 2U;
    }

    /* Apply the software playback reference profile once per stream. */
    aec_ctrl(s->aec, AEC_CTRL_CMD_SET_FLAGS, BK_AEC_FLAGS);
    aec_ctrl(s->aec, AEC_CTRL_CMD_SET_MIC_DELAY, BK_AEC_MIC_DELAY_POINTS);
    aec_ctrl(s->aec, AEC_CTRL_CMD_SET_EC_DEPTH, BK_AEC_EC_DEPTH);
    aec_ctrl(s->aec, AEC_CTRL_CMD_SET_TxRxThr, BK_AEC_TX_RX_THR);
    aec_ctrl(s->aec, AEC_CTRL_CMD_SET_TxRxFlr, BK_AEC_TX_RX_FLR);
    aec_ctrl(s->aec, AEC_CTRL_CMD_SET_REF_SCALE, BK_AEC_REF_SCALE);
    aec_ctrl(s->aec, AEC_CTRL_CMD_SET_VOL, BK_AEC_VOL);
    aec_ctrl(s->aec, AEC_CTRL_CMD_SET_NS_LEVEL, BK_AEC_NS_LEVEL);
    aec_ctrl(s->aec, AEC_CTRL_CMD_SET_NS_PARA, BK_AEC_NS_PARA);
    aec_ctrl(s->aec, AEC_CTRL_CMD_SET_DRC, BK_AEC_DRC);

    s->mode = cfg->mode;
    s->rate_hz = cfg->rate_hz;
    s->channels = cfg->channels;
    *alignment = 4U;
    *out = s;
    return XIAOTAI_OK;
}

static xiaotai_err_t codec_submit(xiaotai_stream_t *stream, const uint8_t *input,
                                  const xiaotai_buffer_t *info, const uint8_t *reference,
                                  uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    if (!stream || !input || !info || !reference || !output || !job) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (stream->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (stream->job_slot.active) return XIAOTAI_ERR_BUSY;

    if (info->bytes == 0U || (info->bytes & 1U) != 0U ||
        info->bytes > info->capacity || info->capacity > BK_CODEC_LIMIT_BYTES) {
        return XIAOTAI_ERR_INVALID_SIZE;
    }

    xiaotai_err_t res = XIAOTAI_OK;
    uint32_t produced = 0U;
    if (capacity < info->bytes) {
        res = XIAOTAI_ERR_INVALID_SIZE;
    } else {
        /* Armino AEC processes 20 ms chunks (160 samples @ 8 kHz, 320 @ 16 kHz). */
        const uint32_t chunk_samples = (stream->rate_hz * 20U) / 1000U;
        const uint32_t total_samples = info->bytes / sizeof(int16_t);
        if (total_samples == 0U || (total_samples % chunk_samples) != 0U) {
            res = XIAOTAI_ERR_INVALID_SIZE;
        } else {
            const int16_t *mic = (const int16_t *)input;
            const int16_t *ref = (const int16_t *)reference;
            int16_t *dst = (int16_t *)output;
            const size_t chunk_bytes = (size_t)chunk_samples * sizeof(int16_t);
            for (uint32_t off = 0U; off < total_samples; off += chunk_samples) {
                if (!aec_reference_active(ref + off, chunk_samples)) {
                    /* Preserve near-end speech when playback reference is silent. */
                    memcpy(dst + off, mic + off, chunk_bytes);
                } else {
                    memcpy(stream->mic_buf, mic + off, chunk_bytes);
                    memcpy(stream->ref_buf, ref + off, chunk_bytes);
                    aec_proc(stream->aec, stream->ref_buf, stream->mic_buf, stream->out_buf);
                    memcpy(dst + off, stream->out_buf, chunk_bytes);
                }
            }
            produced = info->bytes;
        }
    }

    stream->job_slot = (struct xiaotai_job){
        .stream = stream,
        .result = res,
        .produced = res == XIAOTAI_OK ? produced : 0U,
        .active = true,
    };
    *job = &stream->job_slot;
    return XIAOTAI_OK;
}

static xiaotai_err_t codec_wait(xiaotai_job_t *job, uint32_t timeout_ms,
                                xiaotai_err_t *result, uint32_t *produced)
{
    (void)timeout_ms;
    if (!job || !job->stream || !result || !produced) return XIAOTAI_ERR_INVALID_ARG;
    if (!job->active) return XIAOTAI_ERR_INVALID_STATE;
    *result = job->result;
    *produced = job->produced;
    job->active = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t codec_cancel(xiaotai_job_t *job, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (!job || !job->stream) return XIAOTAI_ERR_INVALID_ARG;
    if (!job->active) return XIAOTAI_ERR_INVALID_STATE;
    job->active = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t codec_close(xiaotai_stream_t *stream, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (!stream) return XIAOTAI_ERR_INVALID_ARG;
    stream->closing = true;
    if (stream->job_slot.active) return XIAOTAI_ERR_BUSY;
    xiaotai_mem_free(stream->fallback_buf);
    xiaotai_mem_free(stream->aec);
    xiaotai_mem_free(stream);
    return XIAOTAI_OK;
}

const xiaotai_stream_ops_t bk_codec_ops = {
    .open = codec_open,
    .acquire = NULL,
    .release = NULL,
    .submit = codec_submit,
    .wait = codec_wait,
    .cancel = codec_cancel,
    .close = codec_close,
};
