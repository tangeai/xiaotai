// SPDX-License-Identifier: MIT
#pragma once
/* Acoustic echo canceller: removes what the speaker plays from what the
 * microphone hears, given the speaker's signal as a reference (a codec's
 * loopback channel). 16-bit mono PCM in chunks of a size the canceller fixes
 * (xiaotai_echo_canceller_chunk()), microphone and reference sample-aligned.
 *
 * On ESP-IDF it is Espressif's speech front end (espressif/esp-sr, esp_aec.h),
 * built only when the firmware project pins that component; elsewhere every
 * call answers XIAOTAI_ERR_NOT_SUPPORTED. Plain C: no vendor type here. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xiaotai_echo_canceller xiaotai_echo_canceller_t;

typedef struct {
    uint32_t rate_hz;        /* 16000 */
    uint8_t filter_length;   /* echo tail in blocks, 1..8; 0: 4 */
    bool high_performance;   /* full-duplex high-performance mode; false: low cost */
    uint8_t suppression;     /* residual suppression: 0 normal, 1 aggressive, 2 very aggressive */
} xiaotai_echo_canceller_config_t;

/* [any] True when this build has a canceller. */
bool xiaotai_echo_canceller_available(void);
/* [worker] Creates one; its buffers live in the bulk heap. */
xiaotai_err_t xiaotai_echo_canceller_create(const xiaotai_echo_canceller_config_t *config,
                                            xiaotai_echo_canceller_t **out);
/* [any] Samples of one chunk; 0 for NULL. */
size_t xiaotai_echo_canceller_chunk(const xiaotai_echo_canceller_t *canceller);
/* [the owning task] One chunk: mic and reference in, the cleaned microphone
 * out (any of the three may be the caller's buffers; they are copied). */
xiaotai_err_t xiaotai_echo_canceller_process(xiaotai_echo_canceller_t *canceller, const int16_t *mic,
                                             const int16_t *reference, int16_t *out);
/* [the owning task] NULL is ignored. */
void xiaotai_echo_canceller_destroy(xiaotai_echo_canceller_t *canceller);

#ifdef __cplusplus
}
#endif
