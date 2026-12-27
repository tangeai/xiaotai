// SPDX-License-Identifier: MIT
#pragma once
/* Private forced include for rtc_tirtc.c with the verified JL701N mini SDK.
 * Keep the chip and package ABI out of the public RTC interface. */
#include <stddef.h>
#include "tirtc/tirtc_jl701n.h"

_Static_assert(TIRTC_VERSION_MAJOR == 2 && TIRTC_VERSION_MINOR == 7 && TIRTC_VERSION_PATCH == 0,
               "JL701N mini requires TiRTC 2.7.0");
_Static_assert(sizeof(tirtc_conn_t) == 4 && sizeof(size_t) == 4 && sizeof(TIRTCOPTION) == 4,
               "JL701N handle, length or enum ABI mismatch");
_Static_assert(sizeof(TIRTCFRAMEINFO) == 12 && _Alignof(TIRTCFRAMEINFO) == 1 &&
                   offsetof(TIRTCFRAMEINFO, stream_id) == 0 && offsetof(TIRTCFRAMEINFO, media) == 1 &&
                   offsetof(TIRTCFRAMEINFO, flags) == 2 && offsetof(TIRTCFRAMEINFO, reserved) == 3 &&
                   offsetof(TIRTCFRAMEINFO, ts) == 4 && offsetof(TIRTCFRAMEINFO, length) == 8,
               "JL701N packed frame ABI mismatch");
_Static_assert(sizeof(TIRTCCALLBACKS) == 60 && offsetof(TIRTCCALLBACKS, on_audio) == 16 &&
                   offsetof(TIRTCCALLBACKS, on_command) == 28,
               "JL701N callback ABI mismatch");
_Static_assert(TIRTC_AUDIO_ALAW == 2 && TIRTC_AUDIO_OPUS == 4 &&
                   TIRTC_AUDIOSAMPLE_8K16B1C == 0 && TIRTC_AUDIOSAMPLE_16K16B1C == 1,
               "JL701N audio metadata mismatch");

#if defined(XIAOTAI_RTC_EXTENDED_SDK) && XIAOTAI_RTC_EXTENDED_SDK
#error "JL701N mini does not opt into duplex Opus"
#endif
#if (defined(XIAOTAI_TIRTC_HAS_JITTER) && XIAOTAI_TIRTC_HAS_JITTER != 0) || \
    (defined(XIAOTAI_TIRTC_FIXED_AUDIO) && XIAOTAI_TIRTC_FIXED_AUDIO != 1)
#error "Conflicting JL701N mini audio options"
#endif
#define XIAOTAI_TIRTC_FIXED_AUDIO 1
#define XIAOTAI_TIRTC_HAS_JITTER 0
