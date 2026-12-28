// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/echo_canceller.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/mem.h"
#include <string.h>

extern const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

struct xiaotai_echo_canceller {
    const xiaotai_stream_ops_t *io;
    xiaotai_stream_t *stream;
    xiaotai_job_t *pending;
    xiaotai_buffer_t block;
    uint8_t *pcm[3];
    xiaotai_echo_canceller_t *next;
};

static xiaotai_err_t discover(const xiaotai_codec_aec_ops_t **ops, uint32_t *limit)
{
    const xiaotai_chip_cap_t *api = xiaotai_chip_query(XIAOTAI_CHIP_DISCOVERY);
    if (!api) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (api->struct_size < sizeof(*api)) return XIAOTAI_ERR_INVALID_SIZE;
    if (api->id != XIAOTAI_CHIP_DISCOVERY || api->major != XIAOTAI_CHIP_API_VERSION_MAJOR)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CODEC);
    if (!cap) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->struct_size < sizeof(*cap)) return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t bits = XIAOTAI_CODEC_AEC | XIAOTAI_CODEC_AEC_CONFIG;
    if (cap->id != XIAOTAI_CHIP_CODEC || cap->major != XIAOTAI_CODEC_API_VERSION_MAJOR ||
        cap->minor < 3 || !cap->limit || (cap->features & bits) != bits || !cap->ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->ops_size < sizeof(**ops)) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_codec_aec_ops_t *table = cap->ops;
    const xiaotai_stream_ops_t *io = &table->base.stream;
    if (!table->open_aec || !io->open || !io->submit || !io->wait || !io->cancel || !io->close ||
        ((cap->features & XIAOTAI_CODEC_JPEG_QUALITY) && !table->base.open_jpeg))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    *ops = table;
    *limit = cap->limit;
    return XIAOTAI_OK;
}

bool xiaotai_echo_canceller_available(void)
{
    const xiaotai_codec_aec_ops_t *ops;
    uint32_t limit;
    return !discover(&ops, &limit);
}

enum { WAIT_MS = 100 };
static _Atomic(xiaotai_echo_canceller_t *) deferred;

static void reap(xiaotai_echo_canceller_t *c)
{
    xiaotai_err_t result;
    uint32_t produced;
    if (!c->io->cancel(c->pending, WAIT_MS) ||
        !c->io->wait(c->pending, WAIT_MS, &result, &produced)) c->pending = NULL;
}

/* Legacy destroy consumes the handle. Keep all three loans until close succeeds. */
static bool finish(xiaotai_echo_canceller_t *c)
{
    if (c->pending) reap(c);
    if (c->stream && c->io->close(c->stream, WAIT_MS)) {
        c->next = atomic_load(&deferred);
        while (!atomic_compare_exchange_strong(&deferred, &c->next, c)) {}
        return false;
    }
    for (unsigned i = 0; i < 3; ++i) xiaotai_mem_free(c->pcm[i]);
    xiaotai_mem_free(c);
    return true;
}

void xiaotai_echo_canceller_destroy(xiaotai_echo_canceller_t *c)
{
    if (c) finish(c);
}

static bool retry_deferred(void)
{
    /* Only visit the detached snapshot once, never follow a requeued node. */
    xiaotai_echo_canceller_t *c = atomic_exchange(&deferred, NULL);
    bool done = true;
    while (c) {
        xiaotai_echo_canceller_t *next = c->next;
        if (!finish(c)) done = false;
        c = next;
    }
    return done;
}

xiaotai_err_t xiaotai_echo_canceller_create(const xiaotai_echo_canceller_config_t *cfg,
                                            xiaotai_echo_canceller_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!retry_deferred()) return XIAOTAI_ERR_BUSY;
    const xiaotai_codec_aec_ops_t *ops;
    uint32_t limit;
    xiaotai_err_t err = discover(&ops, &limit);
    if (err) return err;
    if (!cfg || cfg->rate_hz != 16000 || cfg->filter_length > 8 || cfg->suppression > 2)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_echo_canceller_t *c = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*c));
    if (!c) return XIAOTAI_ERR_NO_MEM;
    c->io = &ops->base.stream;
    const xiaotai_stream_config_t stream = {sizeof(stream), 0, XIAOTAI_CODEC_AEC, XIAOTAI_FORMAT_S16LE,
                                            0, 0, cfg->rate_hz, 1};
    const xiaotai_codec_aec_config_t options = {sizeof(options), cfg->filter_length ? cfg->filter_length : 4,
                                                cfg->high_performance, cfg->suppression};
    uint32_t align = 0, samples = 0;
    err = ops->open_aec(&stream, &options, &c->stream, &align, &samples);
    if (!err && (!c->stream || !align || (align & (align - 1)))) err = XIAOTAI_FAIL;
    if (!err && (!samples || samples > limit / 2)) err = XIAOTAI_ERR_INVALID_SIZE;
    if (!err) {
        c->block = (xiaotai_buffer_t){.struct_size = sizeof(c->block), .capacity = 2 * samples, .bytes = 2 * samples};
        if (align < sizeof(void *)) align = sizeof(void *);
        for (unsigned i = 0; i < 3 && !err; ++i) {
            c->pcm[i] = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, align, c->block.bytes);
            if (!c->pcm[i]) err = XIAOTAI_ERR_NO_MEM;
        }
    }
    if (err) return finish(c) ? err : XIAOTAI_ERR_INVALID_STATE;
    *out = c;
    return XIAOTAI_OK;
}

size_t xiaotai_echo_canceller_chunk(const xiaotai_echo_canceller_t *c)
{
    return c ? c->block.bytes / 2 : 0;
}

xiaotai_err_t xiaotai_echo_canceller_process(xiaotai_echo_canceller_t *c, const int16_t *mic,
                                             const int16_t *ref, int16_t *out)
{
    if (!c || !mic || !ref || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (c->pending) return XIAOTAI_ERR_INVALID_STATE;
    uint32_t bytes = c->block.bytes;
    memcpy(c->pcm[0], mic, bytes);
    memcpy(c->pcm[1], ref, bytes);
    xiaotai_job_t *job = NULL;
    xiaotai_err_t err = c->io->submit(c->stream, c->pcm[0], &c->block, c->pcm[1], c->pcm[2], bytes, &job);
    if (err) return err;
    if (!job) return XIAOTAI_FAIL;
    xiaotai_err_t result;
    uint32_t produced;
    err = c->io->wait(job, WAIT_MS, &result, &produced);
    if (err) {
        c->pending = job;
        reap(c);
        return err;
    }
    if (result) return result;
    if (produced != bytes) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(out, c->pcm[2], bytes);
    return XIAOTAI_OK;
}
