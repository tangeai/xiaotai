// SPDX-License-Identifier: MIT
#include <assert.h>
#include "byle_pcm.h"

struct xiaotai_stream { unsigned i; };
struct xiaotai_loan { unsigned i; };
struct xiaotai_job { int active; };
static xt_byle_pcm_t pcm;
static xiaotai_stream_t streams[3];
static xiaotai_loan_t loans[2] = {{0}, {1}};
static xiaotai_job_t job;
static bool active[3], borrowed[2], missing, refuse_close, refuse_release, refuse_cancel;
static unsigned fail_mode, opened, closed, acquired[2], returned[2], alignment = 4;
static _Alignas(16) int16_t blocks[2][XT_BYLE_PCM_MAX];
static xiaotai_buffer_t metadata[2];
static const uint8_t *pending;
static xiaotai_err_t submit_error, device_result;

static xiaotai_err_t start(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out, uint32_t *align)
{
    assert(xt_byle_pcm_stop(&pcm) == XIAOTAI_ERR_BUSY);
    assert(cfg->struct_size == sizeof(*cfg) && cfg->endpoint == 7 && !cfg->width && !cfg->height);
    assert(cfg->format == XIAOTAI_FORMAT_S16LE && cfg->rate_hz == 16000 && cfg->channels == 1);
    unsigned i = cfg->mode == XIAOTAI_PCM_CAPTURE ? 0 : cfg->mode == XIAOTAI_PCM_REFERENCE ? 1 : 2;
    if (i == 2) assert(cfg->mode == XIAOTAI_PCM_PLAYBACK);
    if (cfg->mode == fail_mode) return XIAOTAI_ERR_NO_MEM;
    assert(!active[i]);
    active[i] = true;
    streams[i].i = i;
    *out = &streams[i];
    *align = i == 2 ? alignment : 4;
    ++opened;
    return XIAOTAI_OK;
}

static xiaotai_err_t acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan,
                              const uint8_t **bytes, xiaotai_buffer_t *info, uint32_t ms)
{
    unsigned i = s->i;
    assert(i < 2 && active[i] && !borrowed[i] && !ms && info->struct_size == sizeof(*info));
    if (i && missing) return XIAOTAI_ERR_TIMEOUT;
    *info = metadata[i];
    *bytes = (const uint8_t *)blocks[i];
    *loan = &loans[i];
    borrowed[i] = true;
    ++acquired[i];
    return XIAOTAI_OK;
}

static xiaotai_err_t give_back(xiaotai_loan_t *loan)
{
    unsigned i = loan->i;
    assert(borrowed[i] && active[i]);
    if (i && refuse_release) return XIAOTAI_ERR_BUSY;
    borrowed[i] = false;
    ++returned[i];
    return XIAOTAI_OK;
}

static xiaotai_err_t submit(xiaotai_stream_t *s, const uint8_t *data, const xiaotai_buffer_t *info,
                            const uint8_t *ref, uint8_t *out, uint32_t capacity, xiaotai_job_t **j)
{
    assert(s == &streams[2] && active[2] && !job.active && !ref && !out && !capacity);
    assert(info->struct_size == sizeof(*info) && info->bytes == 640 && info->capacity == 640);
    assert(info->timestamp_us == 89000 && !info->stride && !info->width && !info->height);
    assert(data && !((uintptr_t)data % alignment));
    assert(xt_byle_pcm_stop(&pcm) == XIAOTAI_ERR_BUSY);
    if (submit_error) return submit_error;
    pending = data;
    job.active = 1;
    *j = &job;
    return XIAOTAI_OK;
}

static xiaotai_err_t wait_job(xiaotai_job_t *j, uint32_t ms, xiaotai_err_t *result, uint32_t *n)
{
    assert(j == &job && job.active && !ms);
    if (missing) return XIAOTAI_ERR_TIMEOUT;
    *result = device_result;
    *n = 0;
    job.active = 0;
    return XIAOTAI_OK;
}

static xiaotai_err_t cancel(xiaotai_job_t *j, uint32_t ms)
{
    assert(j == &job && job.active && !ms);
    if (refuse_cancel) return XIAOTAI_ERR_TIMEOUT;
    job.active = 0;
    return XIAOTAI_OK;
}

static xiaotai_err_t finish(xiaotai_stream_t *s, uint32_t ms)
{
    assert(xt_byle_pcm_stop(&pcm) == XIAOTAI_ERR_BUSY);
    assert(!ms && active[s->i] && (s->i == 2 ? !job.active : !borrowed[s->i]));
    if (s->i == 1 && refuse_close) return XIAOTAI_ERR_TIMEOUT;
    active[s->i] = false;
    ++closed;
    return XIAOTAI_OK;
}

static xiaotai_pcm_ops_t io = {start, acquire, give_back, submit, wait_job, cancel, finish};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_PCM, .major = 1, .limit = 640,
    .features = XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_REFERENCE | XIAOTAI_PCM_PLAYBACK,
    .ops_size = sizeof(io), .ops = &io,
};
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_chip_cap_t discovery = {
        .struct_size = sizeof(discovery), .id = XIAOTAI_CHIP_DISCOVERY,
        .major = XIAOTAI_CHIP_API_VERSION_MAJOR, .minor = XIAOTAI_CHIP_API_VERSION_MINOR,
    };
    if (id == XIAOTAI_CHIP_DISCOVERY) return &discovery;
    return id == XIAOTAI_CHIP_PCM ? &cap : NULL;
}
static xiaotai_chip_query_t board = query;

static void lifecycle(void)
{
    assert(xt_byle_pcm_open(&pcm, NULL, 7) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features &= ~XIAOTAI_PCM_REFERENCE;
    assert(xt_byle_pcm_open(&pcm, &board, 7) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features |= XIAOTAI_PCM_REFERENCE;
    --cap.ops_size;
    assert(xt_byle_pcm_open(&pcm, &board, 7) == XIAOTAI_ERR_NOT_SUPPORTED);
    ++cap.ops_size;
    --cap.limit;
    assert(xt_byle_pcm_open(&pcm, &board, 7) == XIAOTAI_ERR_NOT_SUPPORTED);
    ++cap.limit;
    io.cancel = NULL;
    assert(xt_byle_pcm_open(&pcm, &board, 7) == XIAOTAI_ERR_NOT_SUPPORTED && !opened);
    io.cancel = cancel;
    for (unsigned i = 1; i <= 4; i *= 2) {
        fail_mode = i;
        assert(xt_byle_pcm_open(&pcm, &board, 7) == XIAOTAI_ERR_NO_MEM && opened == closed);
    }
    fail_mode = 0;
    alignment = 3;
    refuse_close = true;
    assert(xt_byle_pcm_open(&pcm, &board, 7) == XIAOTAI_ERR_TIMEOUT);
    assert(xt_byle_pcm_open(&pcm, &board, 7) == XIAOTAI_ERR_BUSY);
    refuse_close = false;
    assert(!xt_byle_pcm_stop(&pcm) && opened == closed);
    alignment = 16;
    assert(!xt_byle_pcm_open(&pcm, &board, 7));
}

static void capture(void)
{
    xt_byle_pair_t pair;
    blocks[0][255] = -231;
    blocks[1][255] = 119;
    metadata[0] = metadata[1] = (xiaotai_buffer_t){
        .struct_size = sizeof(metadata[0]), .timestamp_us = 42000, .capacity = 640, .bytes = 512,
    };
    missing = true;
    assert(xt_byle_pcm_read(&pcm, &pair) == XIAOTAI_ERR_TIMEOUT);
    missing = false;
    assert(!xt_byle_pcm_read(&pcm, &pair) && acquired[0] == 1);
    assert(pair.samples == 256 && pair.timestamp_us == 42000);
    assert(pair.mic[255] == -231 && pair.reference[255] == 119);
    metadata[1].timestamp_us++;
    assert(xt_byle_pcm_read(&pcm, &pair) == XIAOTAI_ERR_INVALID_RESPONSE);
    metadata[0].timestamp_us++;
    assert(!xt_byle_pcm_read(&pcm, &pair) && acquired[1] == 2);
    metadata[1].bytes = 510;
    assert(xt_byle_pcm_read(&pcm, &pair) == XIAOTAI_ERR_INVALID_RESPONSE);
    metadata[1].bytes = 641;
    assert(xt_byle_pcm_read(&pcm, &pair) == XIAOTAI_ERR_INVALID_RESPONSE);
    metadata[1].bytes = 512;
    metadata[1].capacity = 511;
    assert(xt_byle_pcm_read(&pcm, &pair) == XIAOTAI_ERR_INVALID_RESPONSE);
    metadata[1].capacity = 640;
    metadata[0].bytes = metadata[1].bytes = 640;
    assert(xt_byle_pcm_read(&pcm, &pair) == XIAOTAI_ERR_INVALID_RESPONSE);
    refuse_release = true;
    assert(xt_byle_pcm_read(&pcm, &pair) == XIAOTAI_ERR_BUSY);
    assert(xt_byle_pcm_read(&pcm, &pair) == XIAOTAI_ERR_INVALID_STATE);
    assert(xt_byle_pcm_stop(&pcm) == XIAOTAI_ERR_BUSY);
    refuse_release = false;
    assert(!xt_byle_pcm_stop(&pcm));
    assert(!xt_byle_pcm_open(&pcm, &board, 7));
    assert(!xt_byle_pcm_read(&pcm, &pair) && pair.samples == 320);
}

static void playback(void)
{
    int16_t data[320] = {145};
    xiaotai_err_t result = 123;
    assert(xt_byle_pcm_submit(&pcm, data, 321, 0) == XIAOTAI_ERR_INVALID_SIZE);
    submit_error = XIAOTAI_ERR_BUSY;
    assert(xt_byle_pcm_submit(&pcm, data, 320, 89000) == XIAOTAI_ERR_BUSY);
    assert(xt_byle_pcm_wait(&pcm, &result) == XIAOTAI_ERR_INVALID_STATE);
    submit_error = XIAOTAI_OK;
    assert(!xt_byle_pcm_submit(&pcm, data, 320, 89000));
    assert(!xt_byle_pcm_wait(&pcm, &result) && result == XIAOTAI_OK);
    assert(!xt_byle_pcm_submit(&pcm, data, 320, 89000));
    result = 123;
    data[0] = 88;
    missing = true;
    assert(xt_byle_pcm_wait(&pcm, &result) == XIAOTAI_ERR_TIMEOUT && result == 123);
    assert(xt_byle_pcm_submit(&pcm, data, 320, 89000) == XIAOTAI_ERR_BUSY);
    assert(*(const int16_t *)pending == 145);
    missing = false;
    device_result = XIAOTAI_FAIL;
    assert(!xt_byle_pcm_wait(&pcm, &result) && result == XIAOTAI_FAIL);
    assert(!xt_byle_pcm_submit(&pcm, data, 320, 89000));
    missing = refuse_cancel = true;
    xt_byle_pair_t pair;
    assert(xt_byle_pcm_read(&pcm, &pair) == XIAOTAI_ERR_TIMEOUT);
    assert(xt_byle_pcm_stop(&pcm) == XIAOTAI_ERR_TIMEOUT);
    assert(!borrowed[0] && !borrowed[1] && job.active);
    assert(xt_byle_pcm_submit(&pcm, data, 320, 89000) == XIAOTAI_ERR_INVALID_STATE);
    assert(*(const int16_t *)pending == 88);
    refuse_cancel = false;
    assert(!xt_byle_pcm_stop(&pcm) && !xt_byle_pcm_stop(&pcm));
}

int main(void)
{
    lifecycle();
    capture();
    playback();
    assert(opened == closed && !job.active);
    assert(acquired[0] == returned[0] && acquired[1] == returned[1]);
    return 0;
}
