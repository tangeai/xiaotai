// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/cloud_service.h"

#if !defined(XIAOTAI_OK) || !defined(XIAOTAI_FAIL) || !defined(XIAOTAI_ERR_INVALID_ARG) || \
    !defined(XIAOTAI_ERR_INVALID_STATE) || !defined(XIAOTAI_ERR_INVALID_SIZE) || \
    !defined(XIAOTAI_ERR_INVALID_RESPONSE) || !defined(XIAOTAI_ERR_TIMEOUT) || \
    !defined(XIAOTAI_ERR_BUSY) || !defined(XIAOTAI_ERR_NO_MEM)
#error "cloud_service.h must expose binding TTS result codes"
#endif

typedef xiaotai_err_t (*fetch_fn)(xiaotai_cloud_service_session *, const char *, uint32_t,
                                  xiaotai_cloud_service_bind_pcm *);
CHECK_TYPE(&xiaotai_cloud_service_bind_fetch_tts, fetch_fn);
CHECK_TYPE((struct xiaotai_cloud_service_bind_pcm *)0, xiaotai_cloud_service_bind_pcm *);
#define PCM_FIELD(name) ((xiaotai_cloud_service_bind_pcm *)0)->name
CHECK_TYPE(PCM_FIELD(data), uint8_t *);
CHECK_TYPE(PCM_FIELD(capacity), size_t);
CHECK_TYPE(PCM_FIELD(size), size_t);
CHECK(sizeof(xiaotai_cloud_service_bind_pcm) == sizeof(uint8_t *) + 2 * sizeof(size_t),
      "only caller buffer and byte counts");
CHECK(XIAOTAI_CLOUD_SERVICE_BIND_TTS_CODE_DIGITS == 6, "six digits");
CHECK(XIAOTAI_CLOUD_SERVICE_BIND_TTS_SAMPLE_RATE_HZ == 8000, "8 kHz");
CHECK(XIAOTAI_CLOUD_SERVICE_BIND_TTS_CHANNELS == 1, "mono");
CHECK(XIAOTAI_CLOUD_SERVICE_BIND_TTS_BITS_PER_SAMPLE == 16, "16-bit PCM");
CHECK(XIAOTAI_CLOUD_SERVICE_BIND_TTS_SAMPLE_BYTES == 2, "whole two-byte samples");
CHECK(XIAOTAI_CLOUD_SERVICE_BIND_TTS_MAX_BYTES == 320u * 1024u, "320 KiB limit");
CHECK(XIAOTAI_CLOUD_SERVICE_BIND_TTS_MAX_BYTES % XIAOTAI_CLOUD_SERVICE_BIND_TTS_SAMPLE_BYTES == 0,
      "limit must fit whole samples");
