// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/echo_canceller.h"
#include "xiaotai/port/codec.h"
#include "xiaotai_mem_host.h"
#include <assert.h>

static xiaotai_chip_cap_t cap;
static bool held, stalled, fail_close;
static unsigned closes;
static const uint8_t *borrowed;

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    static const xiaotai_chip_cap_t api = {.struct_size = sizeof(api), .id = XIAOTAI_CHIP_DISCOVERY,
                                           .major = XIAOTAI_CHIP_API_VERSION_MAJOR};
    return id == XIAOTAI_CHIP_DISCOVERY ? &api : cap.id ? &cap : NULL;
}

static xiaotai_err_t unused(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **s, uint32_t *align)
{
    (void)cfg;
    (void)s;
    (void)align;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t open_aec(const xiaotai_stream_config_t *cfg, const xiaotai_codec_aec_config_t *a,
                              xiaotai_stream_t **s, uint32_t *align, uint32_t *samples)
{
    assert(cfg->mode == XIAOTAI_CODEC_AEC && cfg->channels == 1 && cfg->format == XIAOTAI_FORMAT_S16LE);
    assert(a->filter_blocks == 4 && a->high_performance && a->suppression == 1);
    *align = 32;
    *samples = 3;
    *s = (void *)&cap;
    return XIAOTAI_OK;
}

static xiaotai_err_t submit(xiaotai_stream_t *s, const uint8_t *mic, const xiaotai_buffer_t *b,
                             const uint8_t *ref, uint8_t *out, uint32_t size, xiaotai_job_t **job)
{
    assert(s == (void *)&cap && !held && b->bytes == 6 && size == 6);
    assert(!(((uintptr_t)mic | (uintptr_t)ref | (uintptr_t)out) % 32));
    assert(mic != ref && ref != out && mic != out);
    borrowed = mic;
    held = true;
    *job = (void *)&held;
    return XIAOTAI_OK;
}

static xiaotai_err_t cancel(xiaotai_job_t *job, uint32_t timeout)
{
    assert(timeout && job == (void *)&held && held && borrowed[0] == 17);
    if (stalled) return XIAOTAI_ERR_TIMEOUT;
    held = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t collect(xiaotai_job_t *job, uint32_t timeout, xiaotai_err_t *result, uint32_t *n)
{
    (void)result;
    (void)n;
    return cancel(job, timeout);
}

static xiaotai_err_t finish(xiaotai_stream_t *s, uint32_t timeout)
{
    assert(s == (void *)&cap && timeout);
    ++closes;
    return held || fail_close ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

int main(void)
{
    xiaotai_echo_canceller_config_t cfg = {.rate_hz = 16000, .high_performance = true, .suppression = 1};
    xiaotai_echo_canceller_t *c = (void *)&cap;
    assert(!xiaotai_echo_canceller_available());
    assert(xiaotai_echo_canceller_create(&cfg, &c) == XIAOTAI_ERR_NOT_SUPPORTED && !c);
    const xiaotai_stream_ops_t seven = {unused, NULL, NULL, submit, collect, cancel, finish};
    const xiaotai_codec_jpeg_ops_t eight = {seven, NULL};
    xiaotai_codec_aec_ops_t ops = {eight, open_aec};
    cap = (xiaotai_chip_cap_t){sizeof(cap), XIAOTAI_CHIP_CODEC, 1, 3, 0, XIAOTAI_CODEC_AEC, 8, sizeof(seven), &seven};
    assert(!xiaotai_echo_canceller_available());
    cap.features |= XIAOTAI_CODEC_AEC_CONFIG;
    assert(xiaotai_echo_canceller_create(&cfg, &c) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops = &eight;
    cap.ops_size = sizeof(eight);
    assert(xiaotai_echo_canceller_create(&cfg, &c) == XIAOTAI_ERR_INVALID_SIZE);
    cap.ops = &ops;
    cap.ops_size = sizeof(ops);
    ops.open_aec = NULL;
    assert(!xiaotai_echo_canceller_available());
    ops.open_aec = open_aec;
    cfg.filter_length = 9;
    assert(xiaotai_echo_canceller_create(&cfg, &c) == XIAOTAI_ERR_INVALID_ARG);
    cfg.filter_length = 0;
    assert(!xiaotai_echo_canceller_create(&cfg, &c) && xiaotai_echo_canceller_chunk(c) == 3);
    int16_t pcm[] = {17, 18, 19};
    stalled = true;
    assert(xiaotai_echo_canceller_process(c, pcm, pcm, pcm) == XIAOTAI_ERR_TIMEOUT);
    pcm[0] = 42;
    assert(xiaotai_echo_canceller_process(c, pcm, pcm, pcm) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_echo_canceller_destroy(c);
    assert(held && closes == 1 && xiaotai_mem_host_outstanding() == 4);
    assert(xiaotai_echo_canceller_create(&cfg, &c) == XIAOTAI_ERR_BUSY && !c && closes == 2);
    stalled = false;
    fail_close = true;
    assert(xiaotai_echo_canceller_create(&cfg, &c) == XIAOTAI_ERR_BUSY && !held && closes == 3);
    assert(xiaotai_mem_host_outstanding() == 4);
    fail_close = false;
    assert(!xiaotai_echo_canceller_create(&cfg, &c) && closes == 4);
    xiaotai_echo_canceller_destroy(c);
    assert(closes == 5 && !xiaotai_mem_host_outstanding());
    for (unsigned i = 1; i <= 4; ++i) {
        xiaotai_mem_host_fail_nth(i);
        assert(xiaotai_echo_canceller_create(&cfg, &c) == XIAOTAI_ERR_NO_MEM && !c);
        assert(!xiaotai_mem_host_outstanding());
    }
    return 0;
}
