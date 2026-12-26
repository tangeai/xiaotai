// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include "xiaotai/media_control.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Optional asynchronous control of the one media pipeline. This profile is
 * selected at assembly when opening and releasing devices may stall the
 * control task. Do not mix synchronous prepare/start/stop and asynchronous
 * control. Both profiles use media_frame.h, request_key and get/set_output.
 * No new required symbols for the synchronous profile.
 *
 * One owner serializes requests outside frame callbacks, interrupts and UI
 * rendering. Init and shutdown may wait for workers. The other controls
 * never wait for hardware. Shutdown follows retirement of all frame users.
 * All inputs are copied during the call. No user callbacks or device handles. */
typedef enum {
    XIAOTAI_MEDIA_ASYNC_IDLE = 0,
    XIAOTAI_MEDIA_ASYNC_STARTING,
    XIAOTAI_MEDIA_ASYNC_READY,
    XIAOTAI_MEDIA_ASYNC_STOPPING,
    XIAOTAI_MEDIA_ASYNC_FAILED
} xiaotai_media_async_phase_t;

typedef struct {
    uint32_t generation; /* nonzero, unique, widened unchanged at frame exchange */
    xiaotai_media_audio_pair_t formats;
    xiaotai_playback_policy_t playback; /* DEFAULT for live, BURST for buffered */
    bool allow_pcma_down; /* explicit fallback with PCMA up and packet Opus down */
    bool send_audio, camera; /* initial publication gates, closed by default */
    bool four_three, portrait; /* optional 4:3 capture and portrait presentation */
    bool analysis; /* local observations only, excludes both publication gates */
} xiaotai_media_async_config_t;

/* The assembly initializes the worker once. A successful start queues work,
 * poll phase on control ticks. BUSY if occupied, INVALID for malformed input,
 * UNSUPPORTED for an unavailable profile. A failed generation must also stop.
 * Stop is idempotent and stale commands are ignored. Release resource leases
 * only after IDLE. The same worker may serve subsequent generations. */
xiaotai_media_status_t xiaotai_media_async_init(void);
void xiaotai_media_async_shutdown(void);
xiaotai_media_status_t xiaotai_media_start_async(const xiaotai_media_async_config_t *config);
xiaotai_media_async_phase_t xiaotai_media_async_phase(void);
void xiaotai_media_stop_async(uint32_t generation);

/* Change publication only on the current generation. Privacy preserves stream
 * timing using silence or black frames. STATE for stale privacy requests.
 * Camera idle acknowledges the latest disable after actual device close. */
void xiaotai_media_publish(uint32_t generation, bool audio, bool video);
bool xiaotai_media_camera_idle(uint32_t generation);
xiaotai_media_status_t xiaotai_media_set_privacy(uint32_t generation, bool mic, bool camera);

/* A discontinuity invalidates older packets. Unlike synchronous playback
 * flush, it also closes admission of buffered packets until BEGIN and does
 * not wait for the decoder to acknowledge the change. END lets the final
 * short burst play. Drain includes decoder acknowledgement and output tail.
 * Stale marks have no effect. Stale drain queries return false. */
typedef enum {
    XIAOTAI_MEDIA_ROUND_BEGIN,
    XIAOTAI_MEDIA_ROUND_END,
    XIAOTAI_MEDIA_ROUND_INTERRUPT
} xiaotai_media_round_t;
void xiaotai_media_mark_round(uint32_t generation, xiaotai_media_round_t mark);
bool xiaotai_media_drained(uint32_t generation);

/* Optional receive viewport. The caller owns a packed XRGB8888 destination.
 * The RGB565 borrowed live video source is unchanged. Use an opaque positive
 * route and generation. CONTAIN preserves the whole image, COVER fills the
 * viewport with a centered crop. The clockwise rotation precedes fitting.
 * Configure at startup (fps 1..15, zero selects the default). Reset once per
 * route change. Flush disarms only a matching route and generation. */
typedef enum {
    XIAOTAI_MEDIA_FIT_CONTAIN = 0,
    XIAOTAI_MEDIA_FIT_COVER
} xiaotai_media_fit_t;
typedef struct {
    void *pixels;
    size_t capacity;
    uint16_t width, height;
    int route;
    uint64_t generation, after_sequence;
} xiaotai_media_destination_t;
typedef struct {
    uint64_t sequence;
    bool visible;
} xiaotai_media_picture_t;

xiaotai_media_status_t xiaotai_media_view_init(unsigned fps, unsigned width, unsigned height);
void xiaotai_media_view_shutdown(void);
xiaotai_media_status_t xiaotai_media_view_reset(int route, uint64_t generation,
                                                unsigned rotation_deg, xiaotai_media_fit_t fit);
void xiaotai_media_view_flush(int route, uint64_t generation);

/* One rendering task, at most once per refresh. No retained buffers.
 * BUSY on contention or unchanged sequence. Non-OK leaves both outputs
 * untouched. An invalidated frame is returned black with visible false.
 * Stop submitting reads before shutdown. */
xiaotai_media_status_t xiaotai_media_view_copy(const xiaotai_media_destination_t *dst,
                                               xiaotai_media_picture_t *picture);

#ifdef __cplusplus
}
#endif
