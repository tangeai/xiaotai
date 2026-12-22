// SPDX-License-Identifier: MIT
#include "xiaotai/hal_audio_aec.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/mem.h"
#include <string.h>

typedef xiaotai_hal_audio_aec_t stream_t;
typedef xiaotai_hal_audio_aec_config_t config_t;
typedef xiaotai_hal_audio_aec_caps_t caps_t;
bool xiaotai_hal_board_ready(void);

#ifdef XIAOTAI_AUDIO_AEC
#include "aec_internal.h"

struct xiaotai_hal_audio_aec {
    atomic_bool busy;
    xt_aec_device_t *device;
    caps_t caps;
};

/* Compare distances instead of forming end pointers across unrelated arrays. */
static bool overlaps(const void *a, const void *b, size_t bytes)
{
    uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
    return (x < y ? y - x : x - y) < bytes;
}
#endif

xiaotai_err_t xiaotai_hal_audio_aec_query(const config_t *config, caps_t *caps)
{
    if (!config || !caps || !config->rate_hz || !config->sample_bits) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_hal_board_ready()) return XIAOTAI_ERR_INVALID_STATE;
#ifdef XIAOTAI_AUDIO_AEC
    if (config->rate_hz == XT_AEC_RATE && config->sample_bits == 16) {
        *caps = (caps_t){.rate_hz = config->rate_hz, .frame_samples = XT_AEC_SAMPLES,
                         .reference_channels = 1, .supports_bypass = true};
        return XIAOTAI_OK;
    }
#endif
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_hal_audio_aec_open(const config_t *config, stream_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    caps_t caps;
    xiaotai_err_t result = xiaotai_hal_audio_aec_query(config, &caps);
#ifdef XIAOTAI_AUDIO_AEC
    if (result != XIAOTAI_OK) return result;
    stream_t *stream = xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, sizeof(*stream));
    if (!stream) return XIAOTAI_ERR_NO_MEM;
    atomic_init(&stream->busy, false);
    stream->caps = caps;
    result = xt_aec_create(&stream->device);
    if (result != XIAOTAI_OK) xiaotai_mem_free(stream);
    else *out = stream;
#endif
    return result;
}

xiaotai_err_t xiaotai_hal_audio_aec_process(stream_t *stream, const int16_t *mic, const int16_t *ref,
                                           int16_t *clean, size_t count)
{
    if (!stream || !mic || !clean || !count || count > SIZE_MAX / sizeof(*mic)) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_hal_board_ready()) return XIAOTAI_ERR_INVALID_STATE;
#ifdef XIAOTAI_AUDIO_AEC
    const size_t bytes = count * sizeof(*mic);
    if (count != stream->caps.frame_samples || overlaps(mic, clean, bytes) ||
        (ref && (overlaps(mic, ref, bytes) || overlaps(ref, clean, bytes)))) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange_explicit(&stream->busy, true, memory_order_acquire)) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t result = XIAOTAI_OK;
    if (ref) result = xt_aec_run(stream->device, mic, ref, clean);
    else memcpy(clean, mic, bytes);
    atomic_store_explicit(&stream->busy, false, memory_order_release);
    return result;
#else
    (void)ref;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_hal_audio_aec_close(stream_t *stream)
{
    if (!stream) return XIAOTAI_OK;
    if (!xiaotai_hal_board_ready()) return XIAOTAI_ERR_INVALID_STATE;
#ifdef XIAOTAI_AUDIO_AEC
    /* Caller stops admission and joins before close. Reject a nested close. */
    if (atomic_exchange_explicit(&stream->busy, true, memory_order_acquire)) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t result = xt_aec_destroy(stream->device);
    xiaotai_mem_free(stream);
    return result;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
