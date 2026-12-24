// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/listener.h"
static inline void rec_erase(void *data,size_t n)
{
    volatile unsigned char *p=data;
    while (n--) *p++=0;
}
#define SENSE_PCM_SAMPLES 320u
typedef enum {
    SENSE_ACTIVITY_UNKNOWN=0, SENSE_ACTIVITY_QUIET, SENSE_ACTIVITY_SOUND
} SenseAudioActivity;
typedef enum {
    SENSE_LISTEN_OFF=0, SENSE_LISTEN_WARMUP, SENSE_LISTEN_READY,
    SENSE_LISTEN_BUSINESS, SENSE_LISTEN_PLAYBACK, SENSE_LISTEN_MUTED,
    SENSE_LISTEN_ERROR
} SenseListenState;
typedef struct {
    uint64_t capture_epoch, sample_start, monotonic_ns;
    unsigned sample_count; /* 320 for PCM, 0 for an invalidation/state event. */
    SenseAudioActivity activity;
    SenseListenState state;
    int aed_event, aed_loud, aed_error;
    float aed_db, rms_dbfs;
    int16_t pcm[SENSE_PCM_SAMPLES]; /* real VQE mono S16LE/16000, borrowed. */
} SensePcmFrame;

#define REC_RATE 16000u
#define REC_PREROLL_SAMPLES (5u * REC_RATE)
/* Product policy: confirm a sustained sound, retain five seconds before its
 * confirmation, record at least ten seconds afterward, then finish after a
 * quiet tail or at a total of twenty seconds. */
#define REC_POSTROLL_SAMPLES (10u * REC_RATE)
#define REC_EVENT_MAX_SAMPLES (20u * REC_RATE)
#define REC_SOUND_CONFIRM_SAMPLES (REC_RATE / 5u)
#define REC_QUIET_TAIL_SAMPLES (REC_RATE * 3u / 5u)
#define REC_SOUND_MIN_DBFS (-45.0f)
#define REC_DEFAULT_COOLDOWN_SECONDS 60u
#define REC_CAP_MAX (60u * REC_RATE)
#define REC_BUFFER_COUNT 2u

typedef enum { REC_FREE=0, REC_FILLING, REC_SEALED, REC_SENDING, REC_RETRY_HELD, REC_ERASING } RecBufferState;
typedef struct {
    int16_t *pcm;
    RecBufferState state;
    size_t samples;
    uint64_t sample_start, sample_end, config_revision, capture_epoch;
    unsigned work_epoch;
    unsigned segment_index;
    char event_id[65], request_id[65];
} RecSegment;
typedef struct {
    int16_t *ring, *preroll;
    RecSegment buffers[REC_BUFFER_COUNT];
    unsigned ring_count, ring_head, cap_samples;
    unsigned work_epoch;
    uint64_t ring_start, ring_end, capture_epoch, revision;
    uint64_t frame_ns, expected_next, last_frame_ns;
    uint64_t event_start, event_end, event_next, event_limit;
    uint64_t preroll_start, preroll_end, next_event, dropped_samples, gaps;
    uint64_t cooldown_until_ns;
    unsigned cooldown_seconds;
    unsigned next_segment, sound_samples;
    int current, event_active, event_finishing, have_sequence, enabled;
    xt_capture_state_t state;
    char prefix[17], event_id[65], trigger[24], reason[192];
    SensePcmFrame last;
} RecCapture;

/* Caller serializes these bounded in-memory operations. No hardware/network. */
int rec_capture_init(RecCapture *capture,const char *prefix);
void rec_capture_destroy(RecCapture *capture);
void rec_capture_configure(RecCapture *capture,unsigned cap_samples,uint64_t revision);
void rec_capture_enable(RecCapture *capture,int enabled,const char *reason);
int rec_capture_set_cooldown(RecCapture *capture,unsigned seconds);
void rec_capture_abort(RecCapture *capture,xt_capture_state_t state,const char *reason,int clear_ring);
void rec_capture_feed(RecCapture *capture,const SensePcmFrame *frame,int admit);
void rec_capture_pump(RecCapture *capture);
RecSegment *rec_capture_take(RecCapture *capture);
void rec_capture_release(RecCapture *capture,RecSegment *segment);
void rec_capture_snapshot(const RecCapture *capture,xt_listener_status_t *out);
