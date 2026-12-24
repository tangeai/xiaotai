// SPDX-License-Identifier: MIT
#pragma once
/* Optional logical audio extensions for the media engine. Serialize calls
 * on its control worker, never in interrupts, callbacks or the PCM path.
 * All indices are those of xiaotai_hal_audio_input/output in hal.h. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t input;   /* SIZE_MAX if omitted */
    size_t output;  /* SIZE_MAX if omitted */
} xiaotai_hal_audio_route_t;

#define XIAOTAI_HAL_READY_INPUT   1U /* capture returned */
#define XIAOTAI_HAL_READY_OUTPUT  2U /* playback drained and returned */
#define XIAOTAI_HAL_READY_WORKERS 4U /* previous audio workers and stacks reclaimed */
#define XIAOTAI_HAL_READY_MEMORY  8U /* platform memory admission currently passes */

typedef struct {
    uint32_t observable; /* supported conditions for the selected route */
    uint32_t ready;      /* simultaneously satisfied subset of observable */
    bool kws;            /* usable offline detector on this input, even if busy */
} xiaotai_hal_audio_state_t;

/* [engine] Observe without opening or reserving hardware. Omitted directions
 * have no corresponding bit and no input means kws is false. A valid route
 * without extensions reports zero masks and false. Never report an unknown
 * condition as ready, including when another part keeps the group active.
 * Here and for watch, two omitted indices or NULL out give INVALID_ARG.
 * Missing parts or a route that cannot be observed together give NOT_SUPPORTED.
 * On failure leave the state unchanged. */
xiaotai_err_t xiaotai_hal_audio_state(xiaotai_hal_audio_route_t route,
                                      xiaotai_hal_audio_state_t *out);

typedef struct xiaotai_hal_kws xiaotai_hal_kws_t;
typedef struct xiaotai_hal_audio_watch xiaotai_hal_audio_watch_t;

/* Both callbacks run on a task without provider locks, serialized per handle
 * after successful registration. Echo ctx and generation. Only enqueue copied
 * values without waiting, logging, allocating or reentering the provider.
 * Use a fresh nonzero generation per registration. Ignore queued events for
 * retired generations even after callbacks drain. timestamp_us is monotonic
 * microseconds since boot, in the xiaotai_time_us() clock domain. */
typedef void (*xiaotai_hal_kws_detected_t)(void *ctx, uint32_t generation, uint64_t timestamp_us);
typedef void (*xiaotai_hal_audio_ready_fn_t)(void *ctx, uint32_t generation, uint32_t mask);

/* [engine] For start and watch, NULL callback, NULL out or zero generation
 * give INVALID_ARG. On failure set *out to NULL when writable, never borrow
 * ctx or notify. On success keep ctx valid until stop or unwatch succeeds.
 * Both teardown calls close callback admission and drain for at most
 * timeout_ms (zero polls). Only OK consumes the handle and ends the ctx loan.
 * TIMEOUT retains both for a drain retry, even after a one-shot notification. */

/* [engine] Capture is exclusive with PCM input. BUSY if held, NOT_SUPPORTED
 * without a usable detector or input. A detection never releases capture.
 * Only successful stop confirms microphone return. After the PCM group is
 * closed, start afresh to resume listening. */
xiaotai_err_t xiaotai_hal_kws_start(size_t input, uint32_t generation,
                                    xiaotai_hal_kws_detected_t detected, void *ctx,
                                    xiaotai_hal_kws_t **out);
xiaotai_err_t xiaotai_hal_kws_stop(xiaotai_hal_kws_t *detector, uint32_t timeout_ms);

/* [engine] Atomically subscribe and sample. Notify once with the requested
 * mask when ALL its bits hold together, including if already ready. A zero
 * mask gives INVALID_ARG, any unobservable bit gives NOT_SUPPORTED.
 * Always unwatch, including after notification. The caller owns the deadline.
 * Recheck before use and rearm on contention. Neither observation nor
 * cancellation closes a part, returns a buffer or grants a resource lease. */
xiaotai_err_t xiaotai_hal_audio_watch(xiaotai_hal_audio_route_t route, uint32_t mask,
                                      uint32_t generation, xiaotai_hal_audio_ready_fn_t ready,
                                      void *ctx, xiaotai_hal_audio_watch_t **out);
xiaotai_err_t xiaotai_hal_audio_unwatch(xiaotai_hal_audio_watch_t *watch, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
