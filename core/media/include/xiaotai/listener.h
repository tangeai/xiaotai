// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    XT_CAPTURE_OFF,XT_CAPTURE_WARMUP,XT_CAPTURE_LISTENING,XT_CAPTURE_CAPTURING,
    XT_CAPTURE_TAIL,XT_CAPTURE_SUSPENDED,XT_CAPTURE_BACKPRESSURE,XT_CAPTURE_ERROR,XT_CAPTURE_COOLDOWN
} xt_capture_state_t;
typedef struct {
    uint32_t generation;
    unsigned cap_samples,cooldown,sensitivity;
    uint64_t revision;
    bool capture;
} xt_listener_config_t;
typedef struct {
    uint64_t valid_samples,inferences,gaps,total_us,max_us,triggered;
    unsigned level;
    int error,peak,input_min,input_max;
    float score,max_score,rms,threshold;
    bool ready,warmed,cooldown;
    size_t used,capacity;
} xt_wake_status_t;
typedef struct {
    uint32_t generation,sequence;
    xt_capture_state_t state;
    uint64_t capture_epoch,sample_end,gaps,dropped_samples;
    unsigned segment_index,event_ms,tail_remaining_ms,preroll_ms;
    unsigned cooldown_seconds,cooldown_remaining_ms,pending_segments;
    float rms_dbfs,aed_db;
    int aed_event,aed_loud,detector_error;
    char trigger[24],event_id[65],status[192];
    bool speaking;
    int speech_error;
    xt_wake_status_t wake;
} xt_listener_status_t;
typedef struct {
    uint32_t generation,slot,ticket;
    uint64_t revision,first,last;
    unsigned index;
    char request[65],event[65];
    const int16_t *pcm;
    size_t samples;
} xt_clip_t;
/* Single owner for requests and results. The capture callback only copies
 * one 20 ms frame, never allocates and never waits for a worker. */
int xt_listener_init(void);
int xt_listener_configure(const xt_listener_config_t *config);
void xt_listener_observe(const xt_pcm_observation_t *o);
bool xt_listener_read(uint32_t generation,xt_listener_status_t *status);
bool xt_listener_idle(void);
/* Keep the clip until all consumers finish. Return every loan, even from
 * a retired generation, before destroying the listener. */
bool xt_listener_take(xt_clip_t *out);
void xt_listener_release(xt_clip_t *clip);
/* On success the listener owns the buffer allocated with xiaotai_mem_alloc. */
int xt_listener_speak(uint32_t generation,uint8_t *data,size_t bytes);
void xt_listener_silence(void);
void xt_listener_shutdown(void);

#ifdef __cplusplus
}
#endif
