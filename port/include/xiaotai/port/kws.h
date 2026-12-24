// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_KWS_API_VERSION_MAJOR 1U
#define XIAOTAI_KWS_API_VERSION_MINOR 0U
#define XIAOTAI_KWS_API_VERSION_PATCH 0U

/* Optional offline detector. features = 0, limit = maximum active detectors.
 * endpoint identifies the capture endpoint used by PCM. The port owns model
 * validation and hardware access. Detection does not start a session. */
typedef struct xiaotai_kws xiaotai_kws_t;

/* Serialized task notifications after start succeeds, without provider locks.
 * Echo the caller's nonzero generation. Copy or enqueue only: no blocking,
 * reentry or stop from this callback. Discard stale generations. */
typedef void (*xiaotai_kws_detected_t)(void *ctx, uint32_t generation, uint64_t timestamp_us);

typedef struct {
    /* BUSY if capture is held. NOT_SUPPORTED if no usable detector exists.
     * On success borrow ctx through successful stop. No callback on failure. */
    xiaotai_err_t (*start)(uint32_t endpoint, uint32_t generation, xiaotai_kws_detected_t detected,
                           void *ctx, xiaotai_kws_t **out);
    /* Stop accepting detections. Only OK confirms callback drain, capture
     * return and handle destruction. TIMEOUT retains the handle and ctx for
     * a stop retry. Never infer capture ownership from a stop request.
     * To resume listening, start afresh after PCM close with a new generation. */
    xiaotai_err_t (*stop)(xiaotai_kws_t *, uint32_t timeout_ms);
} xiaotai_kws_ops_t;

#ifdef __cplusplus
}
#endif
