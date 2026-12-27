// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include "xiaotai/port/pcm.h"
#include "integrated_streams.h"
#include "xiaotai_sdk_managed.h"

/* Include only in the board assembly with its generated SDK facts.
 * Private ADC/DAC binding. One owner task serializes the whole group. Never
 * call from IRQs or audio callbacks. Zero-initialize once in stable storage,
 * keep even after a failed open until stop succeeds. All waits are polls. */
enum { XT_BYLE_PCM_RATE = 16000, XT_BYLE_PCM_MAX = XT_BYLE_PCM_RATE / 50 };

typedef struct {
    uint64_t timestamp_us;
    uint32_t samples;
    int16_t mic[XT_BYLE_PCM_MAX], reference[XT_BYLE_PCM_MAX];
} xt_byle_pair_t;

typedef struct {
    const xiaotai_chip_cap_t *cap;
    xiaotai_stream_t *stream[3];
    uint32_t alignment[3];
    struct {
        xiaotai_loan_t *loan;
        const uint8_t *data;
        xiaotai_buffer_t info;
    } input[2];
    xiaotai_job_t *job;
    bool running, busy;
    _Alignas(16) int16_t playback[XT_BYLE_PCM_MAX];
} xt_byle_pcm_t;

enum { XT_BYLE_MIC, XT_BYLE_REF, XT_BYLE_DAC };

static inline xiaotai_err_t xt_byle_pcm_release_input(xt_byle_pcm_t *p, unsigned i)
{
    if (!p->input[i].loan) return XIAOTAI_OK;
    const xiaotai_pcm_ops_t *io = p->cap->ops;
    xiaotai_err_t rc = io->release(p->input[i].loan);
    if (rc) p->running = false; /* Retry only via stop. */
    else {
        p->input[i].loan = NULL;
        p->input[i].data = NULL;
    }
    return rc;
}

/* Group owner only. A timeout keeps both the job and the payload live. */
static inline xiaotai_err_t xt_byle_pcm_cancel(xt_byle_pcm_t *p)
{
    if (!p->job) return XIAOTAI_OK;
    const xiaotai_pcm_ops_t *io = p->cap->ops;
    xiaotai_err_t rc = io->cancel(p->job, 0);
    if (!rc) p->job = NULL;
    return rc;
}

/* Owner holds busy, including during provider calls and open rollback.
 * Keep every failed return/close reachable. Never replay a successful one. */
static inline xiaotai_err_t xt_byle_pcm_drain(xt_byle_pcm_t *p)
{
    const xiaotai_pcm_ops_t *io = p->cap->ops;
    p->running = false;
    xiaotai_err_t pending = xt_byle_pcm_cancel(p);
    for (unsigned i = 0; i < XT_BYLE_DAC; ++i) {
        xiaotai_err_t rc = xt_byle_pcm_release_input(p, i);
        if (!pending) pending = rc;
    }
    if (pending) return pending;
    for (int i = XT_BYLE_DAC; i >= XT_BYLE_MIC; --i) {
        if (!p->stream[i]) continue;
        xiaotai_err_t rc = io->close(p->stream[i], 0);
        if (rc) return rc;
        p->stream[i] = NULL;
    }
    p->cap = NULL;
    return XIAOTAI_OK;
}

static inline xiaotai_err_t xt_byle_pcm_stop(xt_byle_pcm_t *p)
{
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    if (p->busy) return XIAOTAI_ERR_BUSY;
    if (!p->cap) return XIAOTAI_OK;
    p->busy = true;
    xiaotai_err_t rc = xt_byle_pcm_drain(p);
    p->busy = false;
    return rc;
}

/* Discovery is side-effect free. Do not open streams during board init. */
static inline const xiaotai_chip_cap_t *xt_byle_pcm_cap(void *ctx)
{
    if (strcmp(XIAOTAI_SDK_AUDIO_INPUT, "adc") || strcmp(XIAOTAI_SDK_AUDIO_OUTPUT, "dac") ||
        strcmp(XIAOTAI_SDK_AUDIO_AEC_REFERENCE, "dac")) return NULL;
    const xiaotai_chip_cap_t *cap = integrated_cap(ctx, XIAOTAI_CHIP_PCM,
        XIAOTAI_PCM_API_VERSION_MAJOR, 0, XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_REFERENCE |
        XIAOTAI_PCM_PLAYBACK, sizeof(xiaotai_pcm_ops_t));
    if (!cap || cap->limit < XT_BYLE_PCM_MAX * sizeof(int16_t)) return NULL;
    const xiaotai_pcm_ops_t *io = cap->ops;
    if (!usable_stream(io, false) || !usable_stream(io, true)) return NULL;
    return cap;
}

static inline xiaotai_err_t xt_byle_pcm_start(xt_byle_pcm_t *p, void *ctx,
                                               uint32_t endpoint)
{
    const xiaotai_chip_cap_t *cap = xt_byle_pcm_cap(ctx);
    if (!cap) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_pcm_ops_t *io = cap->ops;
    p->cap = cap;
    static const uint32_t modes[] = {XIAOTAI_PCM_CAPTURE, XIAOTAI_PCM_REFERENCE, XIAOTAI_PCM_PLAYBACK};
    for (unsigned i = 0; i <= XT_BYLE_DAC; ++i) {
        const xiaotai_stream_config_t cfg = {
            .struct_size = sizeof(cfg), .endpoint = endpoint, .mode = modes[i],
            .format = XIAOTAI_FORMAT_S16LE, .rate_hz = XT_BYLE_PCM_RATE, .channels = 1,
        };
        xiaotai_err_t rc = io->open(&cfg, &p->stream[i], &p->alignment[i]);
        if (rc) return rc;
        uint32_t a = p->alignment[i];
        if (!p->stream[i] || !a || (a & (a - 1U))) return XIAOTAI_ERR_INVALID_RESPONSE;
        if (i == XT_BYLE_DAC && (uintptr_t)p->playback % a) return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    p->running = true;
    return XIAOTAI_OK;
}

/* ctx points to the board's query function. The port chooses the endpoint
 * number at assembly. A reference is not proof of an AEC processor. */
static inline xiaotai_err_t xt_byle_pcm_open(xt_byle_pcm_t *p, void *ctx,
                                              uint32_t endpoint)
{
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    if (p->busy || p->cap) return XIAOTAI_ERR_BUSY;
    p->busy = true;
    xiaotai_err_t rc = xt_byle_pcm_start(p, ctx, endpoint);
    if (rc && p->cap) {
        xiaotai_err_t cleanup = xt_byle_pcm_drain(p);
        if (cleanup) rc = cleanup;
    }
    p->busy = false;
    return rc;
}

static inline xiaotai_err_t xt_byle_pcm_read_pair(xt_byle_pcm_t *p, xt_byle_pair_t *out)
{
    const xiaotai_pcm_ops_t *io = p->cap->ops;
    for (unsigned i = 0; i < XT_BYLE_DAC; ++i) {
        if (p->input[i].loan) continue;
        xiaotai_buffer_t *b = &p->input[i].info;
        *b = (xiaotai_buffer_t){.struct_size = sizeof(*b)};
        xiaotai_err_t rc = io->acquire(p->stream[i], &p->input[i].loan, &p->input[i].data, b, 0);
        if (rc) return rc; /* A later poll can complete the pair. */
        if (b->struct_size < sizeof(*b) || !p->input[i].loan || !p->input[i].data ||
            (uintptr_t)p->input[i].data % p->alignment[i] || !b->bytes || b->bytes % 2U ||
            b->bytes > sizeof(out->mic) || b->bytes > b->capacity || b->capacity > p->cap->limit ||
            b->stride || b->x || b->y || b->width || b->height) {
            rc = xt_byle_pcm_release_input(p, i);
            return rc ? rc : XIAOTAI_ERR_INVALID_RESPONSE;
        }
    }
    const xiaotai_buffer_t *m = &p->input[XT_BYLE_MIC].info, *r = &p->input[XT_BYLE_REF].info;
    if (m->timestamp_us != r->timestamp_us) {
        /* Keep the newer loan. Dropping both can perpetuate a one-block skew. */
        xiaotai_err_t rc = xt_byle_pcm_release_input(p, m->timestamp_us < r->timestamp_us
                                                     ? XT_BYLE_MIC : XT_BYLE_REF);
        return rc ? rc : XIAOTAI_ERR_INVALID_RESPONSE;
    }
    bool match = m->bytes == r->bytes;
    if (match) {
        memcpy(out->mic, p->input[XT_BYLE_MIC].data, m->bytes);
        memcpy(out->reference, p->input[XT_BYLE_REF].data, m->bytes);
        out->samples = m->bytes / sizeof(int16_t);
        out->timestamp_us = m->timestamp_us;
    }
    xiaotai_err_t mic = xt_byle_pcm_release_input(p, XT_BYLE_MIC);
    xiaotai_err_t ref = xt_byle_pcm_release_input(p, XT_BYLE_REF);
    if (mic || ref) return mic ? mic : ref;
    return match ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_RESPONSE;
}

/* Return one paired native block (up to 20 ms), never pad missing reference.
 * Only success delivers data. All caller buffers must be disjoint from p. */
static inline xiaotai_err_t xt_byle_pcm_read(xt_byle_pcm_t *p, xt_byle_pair_t *out)
{
    if (!p || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (p->busy) return XIAOTAI_ERR_BUSY;
    if (!p->running) return XIAOTAI_ERR_INVALID_STATE;
    p->busy = true;
    xiaotai_err_t rc = xt_byle_pcm_read_pair(p, out);
    p->busy = false;
    return rc;
}

/* Copies samples. One submission at a time. Finish it with wait or stop. */
static inline xiaotai_err_t xt_byle_pcm_submit_gain(xt_byle_pcm_t *p, const void *data,
                                                    size_t samples, uint64_t timestamp_us,
                                                    uint8_t percent)
{
    if (!p || !data) return XIAOTAI_ERR_INVALID_ARG;
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (!samples || samples > XT_BYLE_PCM_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    if (p->busy) return XIAOTAI_ERR_BUSY;
    if (!p->running) return XIAOTAI_ERR_INVALID_STATE;
    if (p->job) return XIAOTAI_ERR_BUSY;
    const xiaotai_pcm_ops_t *io = p->cap->ops;
    const xiaotai_buffer_t info = {
        .struct_size = sizeof(info), .timestamp_us = timestamp_us,
        .bytes = (uint32_t)(samples * sizeof(int16_t)), .capacity = sizeof(p->playback),
    };
    memcpy(p->playback, data, info.bytes);
    if (percent != 100) {
        for (size_t i = 0; i < samples; ++i)
            p->playback[i] = (int16_t)((int32_t)p->playback[i] * percent / 100);
    }
    p->busy = true;
    xiaotai_err_t rc = io->submit(p->stream[XT_BYLE_DAC], (const uint8_t *)p->playback, &info,
                                  NULL, NULL, 0, &p->job);
    if (!rc && !p->job) {
        p->running = false;
        rc = XIAOTAI_ERR_INVALID_RESPONSE;
    }
    p->busy = false;
    return rc;
}

static inline xiaotai_err_t xt_byle_pcm_submit(xt_byle_pcm_t *p, const int16_t *data,
                                                size_t samples, uint64_t timestamp_us)
{
    return xt_byle_pcm_submit_gain(p, data, samples, timestamp_us, 100);
}

/* Only OK consumes the job. Its separate result includes device errors. */
static inline xiaotai_err_t xt_byle_pcm_wait(xt_byle_pcm_t *p, xiaotai_err_t *result)
{
    if (!p || !result) return XIAOTAI_ERR_INVALID_ARG;
    if (p->busy) return XIAOTAI_ERR_BUSY;
    if (!p->running || !p->job) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_pcm_ops_t *io = p->cap->ops;
    uint32_t produced;
    p->busy = true;
    xiaotai_err_t rc = io->wait(p->job, 0, result, &produced);
    if (!rc) {
        p->job = NULL;
        if (produced) *result = XIAOTAI_ERR_INVALID_RESPONSE;
    }
    p->busy = false;
    return rc;
}
