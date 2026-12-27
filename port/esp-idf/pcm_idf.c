// SPDX-License-Identifier: MIT
#include "streams_idf.h"
#include "driver/i2s_common.h"
#include "soc/soc_caps.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"

/* One loan or job per direction. IDF copies into its own DMA buffers.
 * Pump TX on submit and wait, retaining the offset across partial writes. */
typedef struct {
    i2s_chan_handle_t channel;
    uint32_t rate, channels;
    bool open, stopping, pending;
    uint8_t *rx;
    const uint8_t *tx;
    size_t remaining;
    int result;
} pcm_t;
static pcm_t capture, playback;

static pcm_t *direction(uint32_t mode)
{
    if (mode == XIAOTAI_PCM_CAPTURE) return &capture;
    if (mode == XIAOTAI_PCM_PLAYBACK) return &playback;
    return NULL;
}

int bus_route_pcm(uint32_t mode, void *channel, uint32_t rate, uint32_t channels)
{
    pcm_t *p = direction(mode);
    if (!p) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (p->open) return XIAOTAI_ERR_BUSY;
    if (channel) {
        i2s_chan_info_t info = {0};
        int err = i2s_channel_get_info(channel, &info);
        if (err) return err;
        if (info.is_enabled) return XIAOTAI_ERR_BUSY;
        if (!rate || !channels || !info.total_dma_buf_size ||
            info.dir != (p == &capture ? I2S_DIR_RX : I2S_DIR_TX)) return XIAOTAI_ERR_INVALID_ARG;
        bool supported = info.mode == I2S_COMM_MODE_STD && channels <= 2;
#if SOC_I2S_SUPPORTS_TDM
        supported |= info.mode == I2S_COMM_MODE_TDM && channels == 4 && p == &capture;
#endif
        if (!supported) return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    *p = (pcm_t){.channel = channel, .rate = rate, .channels = channels};
    return XIAOTAI_OK;
}

static int pcm_open(const xiaotai_stream_config_t *c, xiaotai_stream_t **out, uint32_t *alignment)
{
    if (!c || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->endpoint) return XIAOTAI_ERR_NOT_FOUND;
    pcm_t *p = direction(c->mode);
    if (!p || c->format != XIAOTAI_FORMAT_S16LE) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!c->rate_hz || !c->channels || c->width || c->height) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->channel) return XIAOTAI_ERR_NOT_FOUND;
    if (p->rate != c->rate_hz || p->channels != c->channels) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (p->open) return XIAOTAI_ERR_BUSY;
    if (p == &capture) {
        p->rx = xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, IDF_PCM_LIMIT);
        if (!p->rx) return XIAOTAI_ERR_NO_MEM;
    }
    int err = i2s_channel_enable(p->channel);
    if (err) {
        if (p->rx) xiaotai_mem_free(p->rx);
        p->rx = NULL;
        return err;
    }
    p->open = true;
    *out = (xiaotai_stream_t *)p;
    *alignment = 2;
    return XIAOTAI_OK;
}

static bool expired(int64_t start, uint32_t timeout)
{
    return timeout != UINT32_MAX && xiaotai_time_us() - start >= (int64_t)timeout * 1000;
}

static int acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data,
                   xiaotai_buffer_t *info, uint32_t timeout)
{
    pcm_t *p = &capture;
    if (s != (xiaotai_stream_t *)p || !loan || !data || !info) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!p->open || p->stopping) return XIAOTAI_ERR_INVALID_STATE;
    if (p->pending) return XIAOTAI_ERR_BUSY;
    const int64_t start = xiaotai_time_us();
    size_t bytes = 0;
    for (;;) {
        int err = i2s_channel_read(p->channel, p->rx, IDF_PCM_LIMIT, &bytes, 0);
        if (err && err != XIAOTAI_ERR_TIMEOUT) return err;
        if (bytes) break;
        if (expired(start, timeout)) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
    }
    if (bytes > IDF_PCM_LIMIT || bytes % (2 * p->channels)) return XIAOTAI_ERR_INVALID_RESPONSE;
    int64_t first = xiaotai_time_us() - (int64_t)bytes * 500000 / p->channels / p->rate;
    *info = (xiaotai_buffer_t){.struct_size = info->struct_size, .capacity = IDF_PCM_LIMIT,
                              .bytes = bytes, .timestamp_us = first > 0 ? first : 0};
    p->pending = true;
    *data = p->rx;
    *loan = (xiaotai_loan_t *)p;
    return XIAOTAI_OK;
}

static int release(xiaotai_loan_t *loan)
{
    if (loan != (xiaotai_loan_t *)&capture) return XIAOTAI_ERR_INVALID_ARG;
    if (!capture.pending) return XIAOTAI_ERR_INVALID_STATE;
    capture.pending = false;
    return XIAOTAI_OK;
}

static void pump(pcm_t *p)
{
    size_t done = 0;
    int err = i2s_channel_write(p->channel, p->tx, p->remaining, &done, 0);
    if (err && err != XIAOTAI_ERR_TIMEOUT) {
        p->result = err;
        return;
    }
    if (done > p->remaining) {
        p->result = XIAOTAI_ERR_INVALID_RESPONSE;
        return;
    }
    p->tx += done;
    p->remaining -= done;
    p->result = p->remaining ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
}

static int submit(xiaotai_stream_t *s, const uint8_t *input, const xiaotai_buffer_t *b,
                  const uint8_t *ref, uint8_t *out, uint32_t capacity, xiaotai_job_t **job)
{
    pcm_t *p = &playback;
    if (s != (xiaotai_stream_t *)p || !input || !b || !job || ref || out || capacity ||
        (uintptr_t)input % 2) return XIAOTAI_ERR_INVALID_ARG;
    if (b->struct_size < sizeof(*b)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!p->open || p->stopping) return XIAOTAI_ERR_INVALID_STATE;
    if (p->pending) return XIAOTAI_ERR_BUSY;
    if (b->stride || b->width || b->height || b->x || b->y) return XIAOTAI_ERR_INVALID_ARG;
    if (!b->bytes || b->bytes > b->capacity || b->capacity > IDF_PCM_LIMIT ||
        b->bytes % (2 * p->channels)) return XIAOTAI_ERR_INVALID_SIZE;
    p->tx = input;
    p->remaining = b->bytes;
    p->pending = true;
    pump(p);
    *job = (xiaotai_job_t *)p;
    return XIAOTAI_OK;
}

static int cancel(xiaotai_job_t *job, uint32_t timeout)
{
    (void)timeout;
    if (job != (xiaotai_job_t *)&playback) return XIAOTAI_ERR_INVALID_ARG;
    if (!playback.pending) return XIAOTAI_ERR_INVALID_STATE;
    playback.pending = false;
    playback.tx = NULL;
    return XIAOTAI_OK;
}

static int pcm_wait(xiaotai_job_t *job, uint32_t timeout, int *result, uint32_t *produced)
{
    pcm_t *p = &playback;
    if (job != (xiaotai_job_t *)p || !result || !produced) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->pending) return XIAOTAI_ERR_INVALID_STATE;
    const int64_t start = xiaotai_time_us();
    while (p->result == XIAOTAI_ERR_TIMEOUT) {
        pump(p);
        if (p->result != XIAOTAI_ERR_TIMEOUT) break;
        if (expired(start, timeout)) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1);
    }
    *result = p->result;
    *produced = 0;
    return cancel(job, 0);
}

static int pcm_close(xiaotai_stream_t *s, uint32_t timeout)
{
    (void)timeout;
    pcm_t *p = (pcm_t *)s;
    if (p != &capture && p != &playback) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->open) return XIAOTAI_ERR_INVALID_STATE;
    p->stopping = true;
    if (p->pending) return XIAOTAI_ERR_BUSY;
    int err = i2s_channel_disable(p->channel);
    if (err) return err;
    if (p->rx) xiaotai_mem_free(p->rx);
    p->rx = NULL;
    p->open = p->stopping = false;
    return XIAOTAI_OK;
}

const xiaotai_pcm_ops_t bus_pcm = {pcm_open, acquire, release, submit, pcm_wait, cancel, pcm_close};
