// SPDX-License-Identifier: MIT
#include "aec_internal.h"
#include "esp_aec.h"
#include "esp_heap_caps.h"
#include "xiaotai/port/mem.h"
#undef NDEBUG
#include <assert.h>
#include "fpu_mock.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static size_t available, largest, dma_available = 32768;
static bool pcm_fail, bulk_fail, filter_fail, low_after, dma_fail;
static int64_t clock_us, duration_us;
static unsigned allocations, filters, logs;
static int last_nlp_level = -1;
static char line[512];
static aec_handle_t handle;
static int16_t captured_mic[XT_AEC_SAMPLES];
static int16_t captured_ref[XT_AEC_SAMPLES];

void test_log(const char *tag, const char *fmt, ...)
{
    assert(tag);
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    ++logs;
}

size_t heap_caps_get_free_size(unsigned caps)
{
    return caps & MALLOC_CAP_DMA ? dma_available : available;
}
size_t heap_caps_get_largest_free_block(unsigned caps)
{
    return (caps & MALLOC_CAP_DMA) && dma_fail && filters ? 8191 : largest;
}
bool xiaotai_mem_has_external(void) { return true; }
void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size)
{
    if (kind == XIAOTAI_MEM_INTERNAL && pcm_fail) return NULL;
    if (kind == XIAOTAI_MEM_BULK && bulk_fail) return NULL;
    void *p = aligned_alloc(alignment, size);
    if (p) {
        /* Poison newly allocated device memory to verify explicit state zeroing. */
        memset(p, 0x5A, size);
        ++allocations;
    }
    return p;
}
void xiaotai_mem_free(void *p) { if (p) --allocations; free(p); }
const char *aec_get_mode_string(int mode) { (void)mode; return "fd"; }
const char *aec_get_nlp_string(int level)
{
    if (level == AEC_NLP_LEVEL_NORMAL) return "normal";
    if (level == AEC_NLP_LEVEL_AGGR) return "aggr";
    if (level == AEC_NLP_LEVEL_VERYAGGR) return "veryaggr";
    return "unknown";
}
aec_handle_t *aec_create_from_config(aec_config_t *cfg)
{
    EXPECT_WORKER();
    last_nlp_level = cfg->nlp_level;
    assert(cfg->filter_length == 4 && cfg->mode == AEC_MODE_FD_LOW_COST);
    assert(cfg->nlp_level == AEC_NLP_LEVEL_NORMAL);
    if (cfg->caps & MALLOC_CAP_INTERNAL) {
        assert(available >= 148 * 1024 && largest >= 16384);
        if (filter_fail) return NULL;
        available = low_after ? 57343 : 57344;
    }
    ++filters;
    return &handle;
}
int aec_get_chunksize(aec_handle_t *h) { assert(h == &handle); return 512; }
void aec_destroy(aec_handle_t *h) { assert(h == &handle); --filters; }
void aec_process(aec_handle_t *h, int16_t *m, int16_t *r, int16_t *o)
{
    assert(h == &handle && m && r);
    memcpy(captured_mic, m, sizeof captured_mic);
    memcpy(captured_ref, r, sizeof captured_ref);
    memset(o, 0, XT_AEC_SAMPLES * sizeof(*o));
    clock_us += duration_us;
}
int64_t xiaotai_time_us(void) { return clock_us; }

static int max_abs_i16(const int16_t *buf, size_t n)
{
    int best = 0;
    for (size_t i = 0; i < n; ++i) {
        int v = buf[i] < 0 ? -(int)buf[i] : (int)buf[i];
        if (v > best) best = v;
    }
    return best;
}

static uint64_t block_energy(const int16_t *buf, size_t n)
{
    uint64_t acc = 0;
    for (size_t i = 0; i < n; ++i) {
        int64_t v = buf[i];
        acc += (uint64_t)(v * v);
    }
    return acc;
}

static void check(size_t bytes, size_t block, const char *reason)
{
    xt_aec_device_t *d = NULL;
    xiaotai_err_t err;
    available = bytes;
    largest = block;
    logs = 0;
    last_nlp_level = -1;
    err = xt_aec_create(&d);
    assert(err == XIAOTAI_OK && d != NULL);
    assert(last_nlp_level == AEC_NLP_LEVEL_NORMAL);
    assert(logs == 1 && strstr(line, reason));
    assert(strstr(line, "nlp=normal") && strstr(line, "hpf=1"));
    assert(strstr(line, strstr(reason, "=ok") ? "mem=internal" : "mem=external"));
    assert(strstr(line, "before_free=") && strstr(line, "before_largest="));
    assert(strstr(line, "after_free=") && strstr(line, "after_largest="));
    err = xt_aec_destroy(d);
    assert(err == XIAOTAI_OK && !filters && !allocations);
}

static void test_hpf_dc_and_50hz(size_t budget)
{
    xt_aec_device_t *d = NULL;
    int16_t mic[XT_AEC_SAMPLES], ref[XT_AEC_SAMPLES], clean[XT_AEC_SAMPLES];
    xiaotai_err_t err;

    /* 1a. Constant DC offset (+10000 / -10000) must decay to near zero. */
    available = budget;
    largest = 53248;
    err = xt_aec_create(&d);
    assert(err == XIAOTAI_OK && d != NULL);
    for (size_t i = 0; i < XT_AEC_SAMPLES; ++i) {
        mic[i] = 10000;
        ref[i] = -10000;
    }
    for (int blk = 0; blk < 4; ++blk) {
        err = xt_aec_run(d, mic, ref, clean);
        assert(err == XIAOTAI_OK);
    }
    assert(max_abs_i16(captured_mic, XT_AEC_SAMPLES) < 50);
    assert(max_abs_i16(captured_ref, XT_AEC_SAMPLES) < 50);
    err = xt_aec_destroy(d);
    assert(err == XIAOTAI_OK && !filters && !allocations);

    /* 1b. 50 Hz mains hum must be attenuated by >= 10 dB (~-12.3 dB theory)
     *     and identical mic/ref inputs must remain bit-exact after HPF. */
    available = budget;
    largest = 53248;
    err = xt_aec_create(&d);
    assert(err == XIAOTAI_OK && d != NULL);
    const double two_cos_50 = 1.9996144809641296;
    double s_prev = 0.0;
    double s_curr = 16000.0 * 0.0196336924606283;
    uint64_t in_energy = 0, out_energy = 0;
    for (int blk = 0; blk < 6; ++blk) {
        for (size_t i = 0; i < XT_AEC_SAMPLES; ++i) {
            double val;
            if (blk == 0 && i == 0) {
                val = 0.0;
            } else if (blk == 0 && i == 1) {
                val = s_curr;
            } else {
                val = two_cos_50 * s_curr - s_prev;
                s_prev = s_curr;
                s_curr = val;
            }
            int32_t q = (int32_t)(val >= 0.0 ? val + 0.5 : val - 0.5);
            mic[i] = (int16_t)q;
            ref[i] = (int16_t)q;
        }
        err = xt_aec_run(d, mic, ref, clean);
        assert(err == XIAOTAI_OK);
        assert(memcmp(captured_mic, captured_ref, sizeof captured_mic) == 0);
        if (blk == 5) {
            in_energy = block_energy(mic, XT_AEC_SAMPLES);
            out_energy = block_energy(captured_mic, XT_AEC_SAMPLES);
        }
    }
    assert(in_energy > 0);
    assert(out_energy * 10ULL < in_energy);
    err = xt_aec_destroy(d);
    assert(err == XIAOTAI_OK && !filters && !allocations);
}

static void test_hpf_1khz_passband_and_phase_match(size_t budget)
{
    static const int16_t sine_1k[16] = {
        0, 6123, 11314, 14782, 16000, 14782, 11314, 6123,
        0, -6123, -11314, -14782, -16000, -14782, -11314, -6123
    };
    xt_aec_device_t *d = NULL;
    int16_t sig[XT_AEC_SAMPLES], clean[XT_AEC_SAMPLES];
    xiaotai_err_t err;

    /* 2. 1 kHz voice passband must stay near 0 dB (~98%-102% amplitude). */
    available = budget;
    largest = 53248;
    err = xt_aec_create(&d);
    assert(err == XIAOTAI_OK && d != NULL);
    for (size_t i = 0; i < XT_AEC_SAMPLES; ++i) sig[i] = sine_1k[i & 15U];
    for (int blk = 0; blk < 4; ++blk) {
        err = xt_aec_run(d, sig, sig, clean);
        assert(err == XIAOTAI_OK);
        assert(memcmp(captured_mic, captured_ref, sizeof captured_mic) == 0);
    }
    const uint64_t in_energy = block_energy(sig, XT_AEC_SAMPLES);
    const uint64_t out_energy = block_energy(captured_mic, XT_AEC_SAMPLES);
    assert(out_energy * 100ULL >= in_energy * 96ULL);
    assert(out_energy * 100ULL <= in_energy * 104ULL);

    /* 3. Asymmetric multi-frequency transient: mic and ref remain sample-identical. */
    for (int blk = 0; blk < 3; ++blk) {
        for (size_t i = 0; i < XT_AEC_SAMPLES; ++i) {
            int32_t v = (int32_t)sine_1k[i & 15U] / 2 +
                        ((i % 7U == 0U) ? 7000 : -2000) + blk * 300;
            sig[i] = (int16_t)v;
        }
        err = xt_aec_run(d, sig, sig, clean);
        assert(err == XIAOTAI_OK);
        assert(memcmp(captured_mic, captured_ref, sizeof captured_mic) == 0);
    }
    err = xt_aec_destroy(d);
    assert(err == XIAOTAI_OK && !filters && !allocations);
}

static void test_hpf_fullscale_saturation_and_reset(size_t budget)
{
    xt_aec_device_t *d = NULL;
    int16_t blk_min[XT_AEC_SAMPLES], blk_max[XT_AEC_SAMPLES];
    int16_t blk_alt[XT_AEC_SAMPLES], blk_zero[XT_AEC_SAMPLES];
    int16_t blk_step[XT_AEC_SAMPLES], clean[XT_AEC_SAMPLES];
    int16_t first_cold[XT_AEC_SAMPLES];
    xiaotai_err_t err;

    for (size_t i = 0; i < XT_AEC_SAMPLES; ++i) {
        blk_min[i] = INT16_MIN;
        blk_max[i] = INT16_MAX;
        blk_alt[i] = (i & 1U) ? INT16_MIN : INT16_MAX;
        blk_zero[i] = 0;
        blk_step[i] = 10000;
    }

    /* 4. Full-scale INT16_MIN -> INT16_MAX step causes ~+63740 linear overshoot:
     *    must saturate cleanly to INT16_MAX without wraparound or NaN, then
     *    settle back to 0 on silence. */
    available = budget;
    largest = 53248;
    err = xt_aec_create(&d);
    assert(err == XIAOTAI_OK && d != NULL);
    err = xt_aec_run(d, blk_min, blk_min, clean);
    assert(err == XIAOTAI_OK);
    assert(captured_mic[0] < -30000);
    assert(memcmp(captured_mic, captured_ref, sizeof captured_mic) == 0);

    err = xt_aec_run(d, blk_max, blk_max, clean);
    assert(err == XIAOTAI_OK);
    assert(captured_mic[0] == INT16_MAX);
    assert(captured_ref[0] == INT16_MAX);
    assert(memcmp(captured_mic, captured_ref, sizeof captured_mic) == 0);

    err = xt_aec_run(d, blk_alt, blk_alt, clean);
    assert(err == XIAOTAI_OK);
    assert(memcmp(captured_mic, captured_ref, sizeof captured_mic) == 0);

    for (int z = 0; z < 4; ++z) {
        err = xt_aec_run(d, blk_zero, blk_zero, clean);
        assert(err == XIAOTAI_OK);
        assert(memcmp(captured_mic, captured_ref, sizeof captured_mic) == 0);
    }
    assert(max_abs_i16(captured_mic, XT_AEC_SAMPLES) == 0);
    err = xt_aec_destroy(d);
    assert(err == XIAOTAI_OK && !filters && !allocations);

    /* Recreate on poisoned memory must start with zeroed HPF state and match
     * another fresh instance bit-for-bit. */
    available = budget;
    largest = 53248;
    err = xt_aec_create(&d);
    assert(err == XIAOTAI_OK && d != NULL);
    err = xt_aec_run(d, blk_step, blk_step, clean);
    assert(err == XIAOTAI_OK);
    assert(captured_mic[0] >= 9725 && captured_mic[0] <= 9727);
    memcpy(first_cold, captured_mic, sizeof first_cold);
    err = xt_aec_destroy(d);
    assert(err == XIAOTAI_OK && !filters && !allocations);

    available = budget;
    largest = 53248;
    err = xt_aec_create(&d);
    assert(err == XIAOTAI_OK && d != NULL);
    err = xt_aec_run(d, blk_step, blk_step, clean);
    assert(err == XIAOTAI_OK);
    assert(memcmp(captured_mic, first_cold, sizeof first_cold) == 0);
    err = xt_aec_destroy(d);
    assert(err == XIAOTAI_OK && !filters && !allocations);
}

int main(void)
{
    const size_t budget = 148 * 1024;
#ifdef TEST_FPU_RUNNER
    for (fpu_mode = NO_JOB; fpu_mode <= SUSPENDED; ++fpu_mode) {
        xt_aec_device_t *failed = (void *)&handle;
        int expected = fpu_mode >= ISR ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_ERR_NO_MEM;
        assert(xt_aec_create(&failed) == expected);
        assert(!failed && !tasks && !allocations && !filters && last_nlp_level == -1);
        finish_worker();
    }
    fpu_mode = WAIT_FIRST;
    check(budget, 53248, "fallback_reason=ok");
    finish_worker();
    fpu_mode = EARLY;
#endif
    check(93783, 53248, "fallback_reason=low_before");
    check(budget - 1, 53248, "fallback_reason=low_before");
    check(budget, 16383, "fallback_reason=fragmented");
    check(budget, 53248, "fallback_reason=ok");
    /* Real CoreS3-Lite H5 live-view measurements (CS3-RC4-P0-02) and SZPI-S3
     * Octal PSRAM camera-open budget (SZPI-RC5-P0-03): before_free around
     * 156-160 KiB fits 95.2-97.5 KiB internal AEC with >56 KiB reserve left,
     * and must not be prematurely rejected by low_before. */
    check(156311, 53248, "fallback_reason=ok");
    check(156693, 53248, "fallback_reason=ok");
    check(159683, 53248, "fallback_reason=ok");
    check(160065, 53248, "fallback_reason=ok");
    pcm_fail = true;
    check(budget, 53248, "fallback_reason=pcm_fail");
    pcm_fail = false;
    filter_fail = true;
    check(budget, 53248, "fallback_reason=filter_fail");
    filter_fail = false;
    low_after = true;
    check(budget, 53248, "fallback_reason=low_after");
    check(156311, 53248, "fallback_reason=low_after");
    low_after = false;
    dma_fail = true;
    check(budget, 53248, "fallback_reason=low_after");
    dma_fail = false;
    dma_available = 32767;
    check(budget, 53248, "fallback_reason=low_after");
    dma_available = 32768;

    xt_aec_device_t *d = NULL;
    xiaotai_err_t err;
    available = budget;
    pcm_fail = bulk_fail = true;
    err = xt_aec_create(&d);
    assert(err == XIAOTAI_ERR_NO_MEM && !d && !filters && !allocations);
    pcm_fail = bulk_fail = false;

    logs = 0;
    err = xt_aec_create(&d);
    assert(err == XIAOTAI_OK && d != NULL);
    int16_t input[XT_AEC_SAMPLES] = {0}, clean[XT_AEC_SAMPLES];
    const int durations[] = {31999, 32000, 32001, -1};
    for (size_t i = 0; i < sizeof durations / sizeof durations[0]; ++i) {
        duration_us = durations[i];
        err = xt_aec_run(d, input, input, clean);
        assert(err == XIAOTAI_OK);
    }
    err = xt_aec_destroy(d);
    assert(err == XIAOTAI_OK && !filters && !allocations);
    assert(logs == 2 && !strcmp(line, "AEC blocks=4 peak_us=32001 late=2"));

    duration_us = 0;
    test_hpf_dc_and_50hz(budget);
    test_hpf_1khz_passband_and_phase_match(budget);
    test_hpf_fullscale_saturation_and_reset(budget);
#ifdef TEST_FPU_RUNNER
    finish_worker();
#endif
    return 0;
}
