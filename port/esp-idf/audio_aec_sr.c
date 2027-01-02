// SPDX-License-Identifier: MIT
#include "aec_internal.h"
#include "esp_aec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "fpu_runner.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include <stdint.h>
#include <string.h>

#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define XT_AEC_MODE AEC_MODE_FD_LOW_COST
#else
#define XT_AEC_MODE AEC_MODE_FD_HIGH_PERF
#endif

#ifndef XT_AEC_NLP_LEVEL
#if defined(CONFIG_IDF_TARGET_ESP32S3)
/* FD_LOW_COST with AGGR NLP heavily suppresses near-end double-talk on compact
 * S3 enclosures; NORMAL preserves near-end intelligibility with zero RAM cost. */
#define XT_AEC_NLP_LEVEL AEC_NLP_LEVEL_NORMAL
#else
#define XT_AEC_NLP_LEVEL AEC_NLP_LEVEL_AGGR
#endif
#endif

#ifndef XT_AEC_HPF_ENABLE
#define XT_AEC_HPF_ENABLE 1
#endif

static const char *const k_tag = "audio_aec_sr";

/* ESP-SR needs mutable 16-byte aligned blocks. Each row is 1024 bytes. */
struct xt_aec_device {
    _Alignas(16) int16_t pcm[3][XT_AEC_SAMPLES];
    aec_handle_t *filter;
    unsigned blocks, peak_us, late;
    /* Matched DF2T biquad states [0]=mic, [1]=ref (16 B internal SRAM). */
    float hpf_z[2][2];
};

#if XT_AEC_HPF_ENABLE
/* 2nd-order Butterworth high-pass filter, fc = 100 Hz @ 16 kHz (DF2T).
 * Applied identically to mic and ref before AEC so the linear echo path
 * G(z) remains phase-matched while attenuating DC and 50/60 Hz hum. */
static void hpf_apply(int16_t *dst, const int16_t *src, float z[2])
{
    static const float b0 = 0.97261390f;
    static const float b1 = -1.94522780f;
    static const float b2 = 0.97261390f;
    static const float a1 = -1.94447766f;
    static const float a2 = 0.94597794f;
    float z1 = z[0];
    float z2 = z[1];

    for (unsigned i = 0; i < XT_AEC_SAMPLES; ++i) {
        const float x = (float)src[i];
        const float y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        if (y >= 32767.0f) {
            dst[i] = INT16_MAX;
        } else if (y <= -32768.0f) {
            dst[i] = INT16_MIN;
        } else if (y >= 0.0f) {
            dst[i] = (int16_t)(y + 0.5f);
        } else if (y < 0.0f) {
            dst[i] = (int16_t)(y - 0.5f);
        } else {
            dst[i] = 0;
        }
    }

    if (!(z1 >= -1e30f && z1 <= 1e30f) || !(z2 >= -1e30f && z2 <= 1e30f)) {
        z1 = 0.0f;
        z2 = 0.0f;
    } else {
        if (z1 > -1e-20f && z1 < 1e-20f) z1 = 0.0f;
        if (z2 > -1e-20f && z2 < 1e-20f) z2 = 0.0f;
    }
    z[0] = z1;
    z[1] = z2;
}
#endif

#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(CONFIG_SPIRAM) && CONFIG_SPIRAM
#define XT_AEC_S3_INTERNAL 1
/* FD low cost, length 4: 62 KiB aligned work arrays, 12 KiB NLP,
 * 12 KiB internal scratch, FFT tables, PCM, handles and alignment (~95.2 KiB
 * measured on CoreS3-Lite). Applies to both Octal and Quad PSRAM ESP32-S3 so
 * real-time Core 0 AEC avoids shared 32 KiB L1 DCache / MSPI0 contention with
 * Core 1 DVP soft-JPEG encoding. Keep the precheck slightly below peak so a
 * real ~155-160 KiB before_free (e.g. after GC0308 camera open) still tries
 * internal SRAM; the post-allocation INTERNAL_RESERVE / DMA_INTERNAL guard
 * below remains the hard rollback fence. */
enum {
    AEC_BUDGET = 92 * 1024,
    /* Duplex DMA opens after AEC: 6 x 240 x (4 + 2) x 2 bytes plus
     * descriptors, queues and channel state. Keep 32 KiB beyond that. */
    PCM_RESERVE = 24 * 1024,
    INTERNAL_RESERVE = 32 * 1024 + PCM_RESERVE,
    DMA_BLOCK = 8 * 1024,
    INTERNAL = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
    DMA_INTERNAL = INTERNAL | MALLOC_CAP_DMA,
};
#else
#define XT_AEC_S3_INTERNAL 0
#endif

static xt_aec_device_t *create_device(aec_config_t *cfg, xiaotai_mem_kind_t kind)
{
    xt_aec_device_t *device = xiaotai_mem_aligned(kind, 16, sizeof(*device));
    if (device) {
        device->blocks = device->peak_us = device->late = 0;
        memset(device->hpf_z, 0, sizeof(device->hpf_z));
        device->filter = aec_create_from_config(cfg);
    }
    return device;
}

#if XT_S3_FPU_ISOLATE
static __attribute__((noinline)) int aec_create_worker(void *arg)
{
    xt_aec_device_t **out = arg;
#else
xiaotai_err_t xt_aec_create(xt_aec_device_t **out)
{
    *out = NULL;
#endif
    const bool external = xiaotai_mem_has_external();
    aec_config_t cfg = {
        .mic_num = 1, .ref_num = 1, .out_num = 1,
        .filter_length = 4, .sample_rate = XT_AEC_RATE,
        .caps = MALLOC_CAP_8BIT | (external ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL),
        .mode = XT_AEC_MODE, .nlp_level = XT_AEC_NLP_LEVEL,
    };
    xt_aec_device_t *device = NULL;
#if XT_AEC_S3_INTERNAL
    const unsigned before = heap_caps_get_free_size(INTERNAL);
    const unsigned largest = heap_caps_get_largest_free_block(INTERNAL);
    const char *reason = "ok";
    if (external) {
        if (before < AEC_BUDGET + INTERNAL_RESERVE) {
            reason = "low_before";
        } else if (largest < 2 * DMA_BLOCK || heap_caps_get_largest_free_block(DMA_INTERNAL) < DMA_BLOCK) {
            reason = "fragmented";
        } else {
            cfg.caps = INTERNAL;
            device = create_device(&cfg, XIAOTAI_MEM_INTERNAL);
            if (!device) {
                reason = "pcm_fail";
            } else if (!device->filter) {
                reason = "filter_fail";
                xiaotai_mem_free(device);
                device = NULL;
            } else if (heap_caps_get_free_size(INTERNAL) < INTERNAL_RESERVE ||
                       heap_caps_get_free_size(DMA_INTERNAL) < PCM_RESERVE + DMA_BLOCK ||
                       heap_caps_get_largest_free_block(DMA_INTERNAL) < DMA_BLOCK) {
                reason = "low_after";
                aec_destroy(device->filter);
                xiaotai_mem_free(device);
                device = NULL;
            }
            if (!device) cfg.caps = MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM;
        }
    }
#endif
    if (!device) device = create_device(&cfg, XIAOTAI_MEM_BULK);
    if (!device || !device->filter) {
        xiaotai_mem_free(device);
        return XIAOTAI_ERR_NO_MEM;
    }
    if (aec_get_chunksize(device->filter) != XT_AEC_SAMPLES) {
        xt_aec_destroy(device);
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    const char *mode_name = aec_get_mode_string(cfg.mode);
    const char *nlp_name = aec_get_nlp_string(cfg.nlp_level);
#if XT_AEC_S3_INTERNAL
    ESP_LOGI(k_tag, "AEC enabled: mode=%s nlp=%s filter=%d mem=%s fallback_reason=%s "
             "before_free=%u before_largest=%u after_free=%u after_largest=%u hpf=%d",
             mode_name ? mode_name : "unknown", nlp_name ? nlp_name : "unknown", cfg.filter_length,
             (cfg.caps & MALLOC_CAP_SPIRAM) ? "external" : "internal", reason, before, largest,
             (unsigned)heap_caps_get_free_size(INTERNAL), (unsigned)heap_caps_get_largest_free_block(INTERNAL),
             (XT_AEC_HPF_ENABLE) ? 1 : 0);
#else
    ESP_LOGI(k_tag, "AEC enabled: mode=%s nlp=%s rate=%dHz chunk=%d mic=%d ref=%d out=%d filter=%d mem=%s hpf=%d",
             mode_name ? mode_name : "unknown", nlp_name ? nlp_name : "unknown",
             cfg.sample_rate, XT_AEC_SAMPLES, cfg.mic_num, cfg.ref_num, cfg.out_num, cfg.filter_length,
             (cfg.caps & MALLOC_CAP_SPIRAM) ? "external" : "internal", (XT_AEC_HPF_ENABLE) ? 1 : 0);
#endif
    *out = device;
    return XIAOTAI_OK;
}

#if XT_S3_FPU_ISOLATE
xiaotai_err_t xt_aec_create(xt_aec_device_t **out)
{
    *out = NULL;
    return xt_fpu_run(aec_create_worker, out);
}
#endif

xiaotai_err_t xt_aec_run(xt_aec_device_t *device, const int16_t *mic, const int16_t *ref, int16_t *clean)
{
    const size_t bytes = sizeof(device->pcm[0]);
    const int64_t start = xiaotai_time_us();
#if XT_AEC_HPF_ENABLE
    hpf_apply(device->pcm[0], mic, device->hpf_z[0]);
    hpf_apply(device->pcm[1], ref, device->hpf_z[1]);
#else
    memcpy(device->pcm[0], mic, bytes);
    memcpy(device->pcm[1], ref, bytes);
#endif
    /* The synchronous SDK function returns void. */
    aec_process(device->filter, device->pcm[0], device->pcm[1], device->pcm[2]);
    const int64_t now = xiaotai_time_us();
    const unsigned us = now > start ? (unsigned)(now - start) : 0U;
    if (us > device->peak_us) device->peak_us = us;
    if (us >= 32000U) ++device->late;
    ++device->blocks;
    memcpy(clean, device->pcm[2], bytes);
    return XIAOTAI_OK;
}

xiaotai_err_t xt_aec_destroy(xt_aec_device_t *device)
{
    ESP_LOGI(k_tag, "AEC blocks=%u peak_us=%u late=%u", device->blocks, device->peak_us, device->late);
    aec_destroy(device->filter);
    xiaotai_mem_free(device);
    return XIAOTAI_OK;
}
