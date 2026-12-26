// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include "xiaotai/media_control.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Optional local analysis on the device media pipeline. One serialized
 * control owner. Initialize once at assembly, poll on control ticks, stop
 * and wait for idle before releasing the respective device lease. Shutdown
 * joins workers. Other calls never wait for inference, playback or network.
 * No frame callback, SDK handles, user interface or alarm decisions here. */
typedef enum {
    XIAOTAI_MEDIA_CAPTURE_OFF = 0,
    XIAOTAI_MEDIA_CAPTURE_WARMUP,
    XIAOTAI_MEDIA_CAPTURE_LISTENING,
    XIAOTAI_MEDIA_CAPTURE_CAPTURING,
    XIAOTAI_MEDIA_CAPTURE_TAIL,
    XIAOTAI_MEDIA_CAPTURE_SUSPENDED,
    XIAOTAI_MEDIA_CAPTURE_BACKPRESSURE,
    XIAOTAI_MEDIA_CAPTURE_ERROR,
    XIAOTAI_MEDIA_CAPTURE_COOLDOWN
} xiaotai_media_capture_state_t;

typedef struct {
    uint32_t generation;
    unsigned cap_samples, cooldown, sensitivity;
    uint64_t revision;
    bool capture;
} xiaotai_media_listener_config_t;

typedef struct {
    uint64_t valid_samples, inferences, gaps, total_us, max_us, triggered;
    unsigned level;
    int error, peak, input_min, input_max;
    float score, max_score, rms, threshold;
    bool ready, warmed, cooldown;
    size_t used, capacity;
} xiaotai_media_wake_status_t;

typedef struct {
    uint32_t generation, sequence;
    xiaotai_media_capture_state_t state;
    uint64_t capture_epoch, sample_end, gaps, dropped_samples;
    unsigned segment_index, event_ms, tail_remaining_ms, preroll_ms;
    unsigned cooldown_seconds, cooldown_remaining_ms, pending_segments;
    float rms_dbfs, aed_db;
    int aed_event, aed_loud, detector_error;
    char trigger[24], event_id[65], status[192];
    bool speaking;
    int speech_error;
    xiaotai_media_wake_status_t wake;
} xiaotai_media_listener_status_t;

typedef struct {
    uint32_t generation, slot, ticket;
    uint64_t revision, first, last;
    unsigned index;
    char request[65], event[65];
    const int16_t *pcm;
    size_t samples;
} xiaotai_media_clip_t;

/* Observes the existing analysis stream. No second microphone. A zeroed
 * configuration stops admission. Otherwise use the stream generation,
 * sensitivity 0..3 (0 disables inference) and, for capture, a nonzero
 * revision, 2..60 seconds of 16 kHz samples and cooldown 30/60/120 seconds.
 * Configuration is copied. Invalid parameters return MEDIA_INVALID. Only a
 * current published snapshot is copied on true. Errors in snapshots are
 * diagnostic values, not action requests. */
xiaotai_media_status_t xiaotai_media_listener_init(void);
xiaotai_media_status_t xiaotai_media_listener_configure(const xiaotai_media_listener_config_t *config);
bool xiaotai_media_listener_read(uint32_t generation, xiaotai_media_listener_status_t *status);
bool xiaotai_media_listener_idle(void);
void xiaotai_media_listener_shutdown(void);

/* True loans a contiguous mono signed PCM16 clip at 16 kHz. Return every
 * loan exactly once after consumers finish, even on revision change or
 * cancellation, before shutdown. Leave the descriptor unchanged. */
bool xiaotai_media_listener_take(xiaotai_media_clip_t *out);
void xiaotai_media_listener_release(xiaotai_media_clip_t *clip);

/* Queue a finite in-memory WAV for the current stream. On OK only, the
 * worker takes ownership of data allocated with xiaotai_mem_alloc. STATE
 * for a stale generation, BUSY for full. Silence cancels pending speech. */
xiaotai_media_status_t xiaotai_media_listener_speak(uint32_t generation, uint8_t *data, size_t bytes);
void xiaotai_media_listener_silence(void);

typedef enum {
    XIAOTAI_MEDIA_VISION_OFF = 0, XIAOTAI_MEDIA_VISION_STARTING,
    XIAOTAI_MEDIA_VISION_ACTIVE, XIAOTAI_MEDIA_VISION_ERROR
} xiaotai_media_vision_state_t;

typedef struct {
    xiaotai_media_vision_state_t state;
    int flame_available, fall_available, flame_detected, fall_suspected;
    int flame_confirmed, fall_confirmed;
    uint64_t sample_ms, same_source_fire_ms;
    unsigned flame_candidate_percent, flame_evidence_percent, flame_alarm_frames, fall_percent;
    uint64_t frames, flame_motion_frames, flame_evidence_frames, flame_confirmed_frames;
    int error;
} xiaotai_media_vision_status_t;

/* Begin queues local processing after a camera lease is granted. Zero
 * generation is INVALID, occupied is BUSY. End is idempotent. Stale end
 * requests have no effect and stale reads return false without writing.
 * Only counters and local evidence leave the pipeline, never camera data. */
xiaotai_media_status_t xiaotai_media_vision_init(void);
xiaotai_media_status_t xiaotai_media_vision_begin(uint32_t generation);
void xiaotai_media_vision_end(uint32_t generation);
bool xiaotai_media_vision_idle(void);
bool xiaotai_media_vision_read(uint32_t generation, xiaotai_media_vision_status_t *out);
void xiaotai_media_vision_shutdown(void);

#ifdef __cplusplus
}
#endif
