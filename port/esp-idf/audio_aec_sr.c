// SPDX-License-Identifier: MIT
#include "aec_internal.h"
#include "esp_aec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "xiaotai/port/mem.h"
#include <string.h>

#if defined(CONFIG_IDF_TARGET_ESP32S3)
#define XT_AEC_MODE AEC_MODE_FD_LOW_COST
#else
#define XT_AEC_MODE AEC_MODE_FD_HIGH_PERF
#endif

static const char *const k_tag = "audio_aec_sr";

/* ESP-SR needs mutable 16-byte aligned blocks. Each row is 1024 bytes. */
struct xt_aec_device {
    _Alignas(16) int16_t pcm[3][XT_AEC_SAMPLES];
    aec_handle_t *filter;
};

xiaotai_err_t xt_aec_create(xt_aec_device_t **out)
{
    *out = NULL;
    xt_aec_device_t *device = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, 16, sizeof(*device));
    if (!device) return XIAOTAI_ERR_NO_MEM;
    aec_config_t cfg = {
        .mic_num = 1, .ref_num = 1, .out_num = 1,
        .filter_length = 4, .sample_rate = XT_AEC_RATE,
        .caps = MALLOC_CAP_8BIT | (xiaotai_mem_has_external() ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL),
        .mode = XT_AEC_MODE, .nlp_level = AEC_NLP_LEVEL_AGGR,
    };
    device->filter = aec_create_from_config(&cfg);
    if (!device->filter) {
        xiaotai_mem_free(device);
        return XIAOTAI_ERR_NO_MEM;
    }
    if (aec_get_chunksize(device->filter) != XT_AEC_SAMPLES) {
        xt_aec_destroy(device);
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    const char *mode_name = aec_get_mode_string(cfg.mode);
    const char *nlp_name = aec_get_nlp_string(cfg.nlp_level);
    ESP_LOGI(k_tag, "AEC enabled: mode=%s nlp=%s rate=%dHz chunk=%d mic=%d ref=%d out=%d filter=%d",
             mode_name ? mode_name : "unknown", nlp_name ? nlp_name : "unknown",
             cfg.sample_rate, XT_AEC_SAMPLES, cfg.mic_num, cfg.ref_num, cfg.out_num, cfg.filter_length);
    *out = device;
    return XIAOTAI_OK;
}

xiaotai_err_t xt_aec_run(xt_aec_device_t *device, const int16_t *mic, const int16_t *ref, int16_t *clean)
{
    const size_t bytes = sizeof(device->pcm[0]);
    memcpy(device->pcm[0], mic, bytes);
    memcpy(device->pcm[1], ref, bytes);
    /* The synchronous SDK function returns void. */
    aec_process(device->filter, device->pcm[0], device->pcm[1], device->pcm[2]);
    memcpy(clean, device->pcm[2], bytes);
    return XIAOTAI_OK;
}

xiaotai_err_t xt_aec_destroy(xt_aec_device_t *device)
{
    aec_destroy(device->filter);
    xiaotai_mem_free(device);
    return XIAOTAI_OK;
}
