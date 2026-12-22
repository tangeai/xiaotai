// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#include "xiaotai/hal_audio_aec.h"
#include "aec_internal.h"
#include <assert.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

typedef xiaotai_hal_audio_aec_t stream_t;
static const xiaotai_board_ops_t board;
const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &board; }

enum { N = 512 };
static int16_t mic[N + 1] = {42}, ref[N + 1] = {7}, clean[N + 1];
static atomic_bool hold, entered;
static int open_error, process_error, close_error;
static stream_t *first;

static void *worker(void *arg)
{
    assert(xiaotai_hal_audio_aec_process(arg, mic, ref, clean, N) == XIAOTAI_OK);
    return NULL;
}

int main(void)
{
    xiaotai_hal_audio_aec_config_t cfg = {16000, 16};
    xiaotai_hal_audio_aec_caps_t caps;
    assert(xiaotai_hal_audio_aec_query(&cfg, &caps) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_hal_audio_aec_close(NULL) == XIAOTAI_OK);
    assert(xiaotai_hal_init() == XIAOTAI_OK);
    assert(xiaotai_hal_audio_aec_query(NULL, &caps) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_audio_aec_query(&cfg, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_audio_aec_open(&cfg, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_audio_aec_open(NULL, &first) == XIAOTAI_ERR_INVALID_ARG && !first);
    cfg.rate_hz = 0;
    assert(xiaotai_hal_audio_aec_query(&cfg, &caps) == XIAOTAI_ERR_INVALID_ARG);
    cfg.rate_hz = 8000;
    assert(xiaotai_hal_audio_aec_open(&cfg, &first) == XIAOTAI_ERR_NOT_SUPPORTED && !first);
    cfg.rate_hz = 16000;
    cfg.sample_bits = 0;
    assert(xiaotai_hal_audio_aec_query(&cfg, &caps) == XIAOTAI_ERR_INVALID_ARG);
    cfg.sample_bits = 24;
    assert(xiaotai_hal_audio_aec_query(&cfg, &caps) == XIAOTAI_ERR_NOT_SUPPORTED);
    cfg.sample_bits = 16;
    assert(xiaotai_hal_audio_aec_query(&cfg, &caps) == XIAOTAI_OK);
    assert(caps.rate_hz == 16000 && caps.frame_samples == N && caps.reference_channels == 1 && caps.supports_bypass);
    open_error = XIAOTAI_ERR_NO_MEM;
    assert(xiaotai_hal_audio_aec_open(&cfg, &first) == open_error && !first);
    open_error = 0;
    assert(xiaotai_hal_audio_aec_open(&cfg, &first) == XIAOTAI_OK);
    stream_t *other;
    assert(xiaotai_hal_audio_aec_open(&cfg, &other) == XIAOTAI_OK && other != first);
    cfg.rate_hz = 0;
    mic[N - 1] = -123;
    ref[N - 1] = 45;
    clean[0] = 99;
    assert(xiaotai_hal_audio_aec_process(NULL, mic, ref, clean, N) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_audio_aec_process(first, NULL, ref, clean, N) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_audio_aec_process(first, mic, ref, NULL, N) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_audio_aec_process(first, mic, mic + 1, clean, N) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_audio_aec_process(first, mic, ref, ref + 1, N) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_audio_aec_process(first, mic, NULL, mic + 1, N) == XIAOTAI_ERR_INVALID_ARG);
    const size_t bad[] = {0, N - 1, N + 1, SIZE_MAX};
    for (unsigned i = 0; i < 4; ++i)
        assert(xiaotai_hal_audio_aec_process(first, mic, ref, clean, bad[i]) == XIAOTAI_ERR_INVALID_ARG);
    assert(clean[0] == 99);
    hold = true;
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, worker, first));
    while (!entered) {}
    assert(xiaotai_hal_audio_aec_process(first, mic, NULL, clean, N) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_hal_audio_aec_close(first) == XIAOTAI_ERR_BUSY);
    hold = false;
    assert(!pthread_join(thread, NULL));
    assert(clean[0] == 35 && clean[N - 1] == -168 && clean[N] == 0);
    assert(xiaotai_hal_audio_aec_process(first, mic, NULL, clean, N) == XIAOTAI_OK);
    assert(!memcmp(clean, mic, N * sizeof(*mic)));
    process_error = XIAOTAI_ERR_TIMEOUT;
    assert(xiaotai_hal_audio_aec_process(first, mic, ref, clean, N) == process_error);
    process_error = 0;
    worker(first);
    assert(clean[0] == 36);
    worker(other);
    assert(clean[0] == 35 && clean[N - 1] == -168 && clean[N] == 0);
    close_error = XIAOTAI_FAIL;
    assert(xiaotai_hal_audio_aec_close(first) == XIAOTAI_FAIL);
    close_error = 0;
    assert(xiaotai_hal_audio_aec_close(other) == XIAOTAI_OK);
    cfg.rate_hz = 16000;
    for (int i = 0; i < 1000; ++i) {
        assert(xiaotai_hal_audio_aec_open(&cfg, &first) == XIAOTAI_OK);
        worker(first);
        assert(clean[0] == 35 && clean[N - 1] == -168 && clean[N] == 0);
        assert(xiaotai_hal_audio_aec_close(first) == XIAOTAI_OK);
    }
}

/* Deterministic history marker, only linked into this test. */

struct xt_aec_device {
    int blocks;
};

xiaotai_err_t xt_aec_create(xt_aec_device_t **out)
{
    if (open_error) return open_error;
    *out = calloc(1, sizeof(**out));
    return *out ? XIAOTAI_OK : XIAOTAI_ERR_NO_MEM;
}

xiaotai_err_t xt_aec_run(xt_aec_device_t *device, const int16_t *input, const int16_t *reference, int16_t *output)
{
    if (hold) {
        assert(xiaotai_hal_audio_aec_process(first, input, NULL, output, N) == XIAOTAI_ERR_BUSY);
        assert(xiaotai_hal_audio_aec_close(first) == XIAOTAI_ERR_BUSY);
        entered = true;
        while (hold) {}
    }
    if (process_error) return process_error;
    for (size_t i = 0; i < N; ++i) output[i] = (int16_t)(input[i] - reference[i] + device->blocks);
    ++device->blocks;
    return XIAOTAI_OK;
}

xiaotai_err_t xt_aec_destroy(xt_aec_device_t *device)
{
    free(device);
    return close_error;
}
