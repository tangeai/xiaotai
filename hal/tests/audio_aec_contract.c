// SPDX-License-Identifier: MIT
#include "xiaotai/hal_audio_aec.h"

/* Check a standalone consumer without linking an AEC backend. */
#ifdef __cplusplus
#include <type_traits>
#define CHECK_TYPE(expr, type) static_assert(std::is_same<decltype(expr), type>::value, #expr)
#else
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#endif

typedef xiaotai_hal_audio_aec_t aec_t;
typedef xiaotai_hal_audio_aec_caps_t caps_t;
typedef xiaotai_hal_audio_aec_config_t config_t;

CHECK_TYPE(&xiaotai_hal_audio_aec_query, xiaotai_err_t (*)(const config_t *, caps_t *));
CHECK_TYPE(&xiaotai_hal_audio_aec_open, xiaotai_err_t (*)(const config_t *, aec_t **));
CHECK_TYPE(&xiaotai_hal_audio_aec_process,
           xiaotai_err_t (*)(aec_t *, const int16_t *, const int16_t *, int16_t *, size_t));
CHECK_TYPE(&xiaotai_hal_audio_aec_close, xiaotai_err_t (*)(aec_t *));

#define FIELD(record, member, type) CHECK_TYPE(((record *)0)->member, type)
FIELD(config_t, rate_hz, uint32_t);
FIELD(config_t, sample_bits, uint8_t);
FIELD(caps_t, rate_hz, uint32_t);
FIELD(caps_t, frame_samples, size_t);
FIELD(caps_t, reference_channels, uint8_t);
FIELD(caps_t, supports_bypass, bool);
