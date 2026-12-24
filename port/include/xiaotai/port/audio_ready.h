// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_AUDIO_READY_API_VERSION_MAJOR 1U
#define XIAOTAI_AUDIO_READY_API_VERSION_MINOR 0U
#define XIAOTAI_AUDIO_READY_API_VERSION_PATCH 0U

/* Optional physical readiness for a PCM endpoint. features = observable
 * conditions, limit = maximum concurrent watches. Use a nonzero subset of
 * features. Reject unknown or unsupported requests with NOT_SUPPORTED.
 * The port owns the physical thresholds. No lease or session policy here. */
#define XIAOTAI_AUDIO_READY_CAPTURE 1U  /* capture path returned */
#define XIAOTAI_AUDIO_READY_PLAYBACK 2U /* playback path drained and returned */
#define XIAOTAI_AUDIO_READY_WORKERS 4U  /* prior workers stopped and stacks reclaimed */
#define XIAOTAI_AUDIO_READY_MEMORY 8U   /* platform memory admission currently passes */

typedef struct xiaotai_audio_watch xiaotai_audio_watch_t;

/* Called at most once per watch on a task without provider locks. Echo the
 * nonzero generation and requested mask. Enqueue only. Never wait or call
 * back into the provider. Ignore events for retired generations. */
typedef void (*xiaotai_audio_ready_fn_t)(void *ctx, uint32_t generation, uint32_t mask);

typedef struct {
    /* Return the currently ready subset, possibly zero. An observation does
     * not reserve anything or invalidate outstanding PCM jobs/loans. */
    xiaotai_err_t (*snapshot)(uint32_t endpoint, uint32_t mask, uint32_t *ready);
    /* Atomically subscribe and sample. Notify after successful registration
     * when ALL requested conditions hold together, including already ready.
     * Recheck before use. On contention retire the watch and arm a new one.
     * Caller owns the deadline. Failed registration never borrows ctx. */
    xiaotai_err_t (*watch)(uint32_t endpoint, uint32_t mask, uint32_t generation,
                           xiaotai_audio_ready_fn_t notify, void *ctx, xiaotai_audio_watch_t **out);
    /* Required even after notification. Cancel and drain pending callbacks.
     * Only OK consumes the handle and ends the ctx loan. TIMEOUT keeps both
     * valid for retry. Cancellation never forces hardware release. */
    xiaotai_err_t (*unwatch)(xiaotai_audio_watch_t *, uint32_t timeout_ms);
} xiaotai_audio_ready_ops_t;

#ifdef __cplusplus
}
#endif
