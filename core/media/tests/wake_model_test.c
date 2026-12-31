// SPDX-License-Identifier: MIT
/* Exercise the same static inference code as the target using synthetic data only. */
#include "../sense/kws_features.h"
#include "../sense/wake.h"
#include "xiaotai/port/os.h"
#include "../sense/classifier.h"
#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#ifdef XT_WAKE_TEST_DRIVER
#include "../sense/local.h"
#include "xiaotai/hal_tensor.h"
#include <stdatomic.h>

/* Exercise the checked-in feature extractor and matching head. Only the
 * inference engine is replaced here. ARM replays use the actual engine. */
struct xiaotai_hal_tensor { xiaotai_task_t task; };
static struct xiaotai_hal_tensor device;
static uint8_t samples[KWS_FEATURE_INPUT_SIZE];
static int8_t embedding[KWS_FEATURE_OUTPUT_SIZE];
static atomic_uint close_count;
static atomic_bool fail_close, wrong_shape, wrong_scale, missing, live;
xiaotai_err_t xiaotai_hal_tensor_open(uint32_t slot, xiaotai_hal_tensor_t **out,
                                      xiaotai_hal_tensor_input_t *in,
                                      xiaotai_hal_tensor_format_t *formats, uint32_t count)
{
    assert(slot == XT_FEATURE_MODEL_SLOT && count == 1 && !live);
    *out = NULL;
    if (missing) return XIAOTAI_ERR_NOT_SUPPORTED;
    assert(!xiaotai_task_borrow_current(&device.task));
    live = true;
    *out = &device;
    *in = (xiaotai_hal_tensor_input_t){
        .data = samples, .workspace_used = 1024, .workspace_capacity = 4096,
        .format = {.shape = {1, wrong_shape ? 97 : 98, 32}, .bytes = sizeof(samples),
                   .signed_bytes = true, .zero_point = -128, .scale = KWS_FEATURE_INPUT_SCALE}};
    *formats = (xiaotai_hal_tensor_format_t){
        .shape = {1, 256}, .bytes = sizeof(embedding), .signed_bytes = true,
        .zero_point = KWS_FEATURE_OUTPUT_ZERO, .scale = wrong_scale ? .1f : KWS_FEATURE_OUTPUT_SCALE};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_tensor_reclaim(void)
{
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_tensor_close(xiaotai_hal_tensor_t *model)
{
    assert(model == &device && live && xiaotai_task_is_current(&device.task));
    ++close_count;
    if (atomic_exchange(&fail_close, false)) return XIAOTAI_ERR_BUSY;
    live = false;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_tensor_run(xiaotai_hal_tensor_t *model, const void **out, uint32_t count)
{
    assert(count == 1 && model == &device && live && xiaotai_task_is_current(&device.task));
    memset(embedding, (uint8_t)KWS_FEATURE_OUTPUT_ZERO, sizeof(embedding));
    *out = embedding;
    return XIAOTAI_OK;
}

static void worker_close(void)
{
    const xiaotai_media_config_t mic = {.capture = true};
    const xiaotai_media_local_options_t scores = {.version = XIAOTAI_MEDIA_LOCAL_VERSION,
        .bytes = sizeof(scores), .flags = XIAOTAI_MEDIA_LOCAL_SCORES, .threshold_ppm = 850000};
    missing = true;
    xt_local_prepare(1, &mic);
    assert(xiaotai_media_enable_local(1, &scores) == XIAOTAI_MEDIA_UNSUPPORTED && !live);
    missing = false;
    wrong_scale = true;
    assert(xiaotai_media_enable_local(1, &scores) == XIAOTAI_MEDIA_IO && !live);
    wrong_scale = false;
    wrong_shape = fail_close = true;
    unsigned before = close_count;
    assert(xiaotai_media_enable_local(1, &scores) == XIAOTAI_MEDIA_IO && !live);
    assert(close_count == before + 2);
    wrong_shape = false;
    assert(!xiaotai_media_enable_local(1, &scores) && live);
    xt_local_start();
    fail_close = true;
    before = close_count;
    assert(xt_sense_stop(2000) == XIAOTAI_MEDIA_IO);
    assert(close_count == before + 2 && !live);
    xt_local_prepare(2, &mic);
    assert(!xiaotai_media_enable_local(2, &scores));
    assert(!xt_sense_stop(2000) && !live);
}
#endif

static int8_t input[KWS_FEATURE_INPUT_SIZE], output[KWS_FEATURE_OUTPUT_SIZE];
static int16_t pcm[KWS_FEATURE_PCM_SAMPLES];
static kws_features_t frontend;

static void vector(FILE *dump, unsigned index)
{
    int8_t again[sizeof output];
    float score = -1.0f;
    if (index < 2) {
        for (unsigned i = 0; i < sizeof input; ++i)
            input[i] = index ? (int8_t)((int)(i % 256) - 128) : -128;
    } else {
        uint32_t state = index;
        for (size_t i = 0; i < KWS_FEATURE_PCM_SAMPLES; ++i) {
            state = 1664525u * state + 1013904223u;
            pcm[i] = (int16_t)((int)(state >> 17) - 16384);
        }
        assert(!kws_features_extract(&frontend, pcm, KWS_FEATURE_PCM_SAMPLES, input, sizeof input));
    }
    assert(!xt_classifier_run(input, sizeof input, output, sizeof output));
    assert(!xt_classifier_run(input, sizeof input, again, sizeof again));
    assert(!memcmp(output, again, sizeof output));
    assert(!kws_features_score(output, sizeof output, &score));
    assert(isfinite(score) && score >= 0.0f && score <= 1.0f);
    printf("vector=%u probability=%.9g\n", index, (double)score);
    if (dump) {
        assert(fwrite(input, 1, sizeof input, dump) == sizeof input);
        assert(fwrite(output, 1, sizeof output, dump) == sizeof output);
        assert(fwrite(&score, sizeof score, 1, dump) == 1);
    }
}

static void stream(void)
{
    xiaotai_media_wake_status_t v;
    SensePcmFrame f = {.state = SENSE_LISTEN_READY};
    xt_wake_configure(850000, &v);
    assert(v.ready && !v.error && v.threshold == .85f);
    f.monotonic_ns = (uint64_t)xiaotai_time_us() * 1000;
    xt_wake_feed(&f, &v);
    assert(v.gaps == 1 && !v.valid_samples && !v.warmed);
    f.sample_count = SENSE_PCM_SAMPLES;
    for (unsigned i = 0; i < 51; ++i) {
        f.sample_start = i * SENSE_PCM_SAMPLES;
        f.monotonic_ns = (uint64_t)xiaotai_time_us() * 1000;
        xt_wake_feed(&f, &v);
    }
    assert(v.inferences == 1 && !v.error && !v.triggered);
    assert(v.valid_samples == 51 * SENSE_PCM_SAMPLES);
    f.sample_start += SENSE_PCM_SAMPLES + 1;
    f.monotonic_ns = (uint64_t)xiaotai_time_us() * 1000;
    xt_wake_feed(&f, &v);
    assert(v.gaps == 2 && !v.warmed);
    xt_wake_configure(0, &v);
    assert(!v.ready && !v.threshold_ppm && !v.error);
}

static void check_hop(unsigned threshold, unsigned expected)
{
    xiaotai_media_wake_status_t v;
    SensePcmFrame f = {.state = SENSE_LISTEN_READY, .sample_count = SENSE_PCM_SAMPLES};
    xt_wake_configure(threshold, &v);
    assert(v.ready && !v.error && v.threshold_ppm == threshold);
    for (unsigned i = 0; i < 59; ++i) {
        f.sample_start = i * SENSE_PCM_SAMPLES;
        f.monotonic_ns = (uint64_t)xiaotai_time_us() * 1000;
        xt_wake_feed(&f, &v);
    }
    assert(v.inferences == expected && !v.error && !v.gaps && !v.triggered);
    xt_wake_configure(0, &v);
}

int main(int argc, char **argv)
{
    size_t capacity = 0, used = 0;
    FILE *dump = NULL;
    assert(argc == 1 || argc == 2);
    if (argc == 2) {
        dump = fopen(argv[1], "wb");
        assert(dump);
    }
#ifdef XT_WAKE_TEST_DRIVER
    worker_close();
#endif
    assert(!kws_features_init(&frontend));
    for (unsigned i = 0; i < 2; ++i) {
        assert(xt_classifier_run(input, sizeof input, output, sizeof output) == -ENODEV);
        assert(!xt_classifier_open(&used, &capacity));
        assert(used && used <= capacity && capacity <= 64u * 1024u);
        printf("arena=%zu/%zu\n", used, capacity);
        assert(xt_classifier_run(input, sizeof input - 1, output, sizeof output) == -EINVAL);
        assert(xt_classifier_run(input, sizeof input, NULL, sizeof output) == -EINVAL);
        assert(xt_classifier_run(input, sizeof input, output, sizeof output - 1) == -EINVAL);
        for (unsigned j = 0; j < 3; ++j) vector(dump, i * 3 + j);
        assert(!xt_classifier_close());
        assert(!xt_classifier_close());
    }
    if (dump) assert(!fclose(dump));
    stream();
#ifdef XT_WAKE_HIGH_HOP_MS
    check_hop(700000, 3);
#else
    check_hop(700000, 2);
#endif
    check_hop(850000, 2);
    check_hop(950000, 2);
    assert(xt_classifier_open(NULL, &capacity) == -EINVAL);
    assert(xt_classifier_open(&used, NULL) == -EINVAL);
    assert(xt_classifier_run(input, sizeof input, output, sizeof output) == -ENODEV);
    return 0;
}
