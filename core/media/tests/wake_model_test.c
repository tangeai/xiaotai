// SPDX-License-Identifier: MIT
/* Exercise the same static inference code as the target using synthetic data only. */
#include "../sense/kws_features.h"
#include "../sense/wake.h"
#include "xiaotai/port/os.h"
#include "xiaotai/wake_inference.h"
#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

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
    assert(!xt_hal_wake_run(input, sizeof input, output, sizeof output));
    assert(!xt_hal_wake_run(input, sizeof input, again, sizeof again));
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
    xt_wake_status_t v;
    SensePcmFrame f = {.state = SENSE_LISTEN_READY};
    xt_wake_configure(2, &v);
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
    assert(!v.ready && !v.level && !v.error);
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
    assert(!kws_features_init(&frontend));
    for (unsigned i = 0; i < 2; ++i) {
        assert(xt_hal_wake_run(input, sizeof input, output, sizeof output) == -ENODEV);
        assert(!xt_hal_wake_open(&used, &capacity));
        assert(used && used <= capacity && capacity <= 64u * 1024u);
        printf("arena=%zu/%zu\n", used, capacity);
        assert(xt_hal_wake_run(input, sizeof input - 1, output, sizeof output) == -EINVAL);
        assert(xt_hal_wake_run(input, sizeof input, NULL, sizeof output) == -EINVAL);
        assert(xt_hal_wake_run(input, sizeof input, output, sizeof output - 1) == -EINVAL);
        for (unsigned j = 0; j < 3; ++j) vector(dump, i * 3 + j);
        xt_hal_wake_close();
        xt_hal_wake_close();
    }
    if (dump) assert(!fclose(dump));
    stream();
    assert(xt_hal_wake_open(NULL, &capacity) == -EINVAL);
    assert(xt_hal_wake_open(&used, NULL) == -EINVAL);
    assert(xt_hal_wake_run(input, sizeof input, output, sizeof output) == -ENODEV);
    return 0;
}
