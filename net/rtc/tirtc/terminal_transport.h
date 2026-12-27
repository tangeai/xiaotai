// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Terminal transport values. A link is an opaque identity, never dereferenced
 * by a consumer. The adapter translates frame headers, not payloads. */
typedef void *xt_rtc_link_t;
typedef struct {
    uint8_t stream_id, media, flags, reserved;
    uint32_t ts, length;
} xt_rtc_frame_t;
typedef void (*xt_rtc_connected_t)(int error, xt_rtc_link_t link, void *context);
typedef void (*xt_rtc_response_t)(const char *body, void *context);

/* These existing values also appear in diagnostics and persisted media.
 * The SDK-facing translation unit checks them against each linked SDK. */
enum {
    XT_RTC_PCM = 1, XT_RTC_ALAW = 2, XT_RTC_OPUS = 4, XT_RTC_AUDIO_LAST = 64,
    XT_RTC_JPEG = 65, XT_RTC_KEY_FRAME = 1, XT_RTC_MONO_8K = 0, XT_RTC_MONO_16K = 1,
    XT_RTC_NOT_INITIALIZED = -40001, XT_RTC_INVALID_HANDLE = -40002,
    XT_RTC_INVALID_PARAMETER = -40003, XT_RTC_TIMEOUT = -40005, XT_RTC_BUSY = -40006,
    XT_RTC_REMOTE_CLOSE = -40008, XT_RTC_NO_RESOURCE = -40010, XT_RTC_INTERNAL = -40013
};

static inline bool xt_rtc_is_audio(unsigned media)
{
    return media >= XT_RTC_PCM && media <= XT_RTC_AUDIO_LAST;
}

const char *xt_rtc_error(int error);
int xt_rtc_request(const char *path, const char *body, xt_rtc_response_t response, void *context);
