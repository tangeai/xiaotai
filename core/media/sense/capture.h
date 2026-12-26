// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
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
/* Detector window: confirm a sustained sound, retain five seconds before its
 * confirmation, record at least ten seconds afterward, then finish after a
 * quiet tail or at a total of twenty seconds. */
#define REC_POSTROLL_SAMPLES (10u * REC_RATE)
#define REC_EVENT_MAX_SAMPLES (20u * REC_RATE)
#define REC_SOUND_CONFIRM_SAMPLES (REC_RATE / 5u)
#define REC_QUIET_TAIL_SAMPLES (REC_RATE * 3u / 5u)
#define REC_SOUND_MIN_DBFS (-45.0f)
#define REC_CAP_MAX (60u * REC_RATE)
#define REC_BUFFER_COUNT 2u

typedef enum { REC_FREE, REC_FILLING, REC_SEALED, REC_LENT } RecBufferState;
typedef struct {
    int16_t *pcm;
    RecBufferState state;
    size_t samples;
    uint64_t sample_start, sample_end, sequence;
} RecSegment;
typedef struct {
    int16_t *ring, *preroll;
    RecSegment buffers[REC_BUFFER_COUNT];
    unsigned ring_count, ring_head, cap_samples, holdoff_ms;
    uint64_t ring_start, ring_end, frame_ns;
    uint64_t event_start, event_end, event_next, event_limit;
    uint64_t preroll_start, preroll_end, next_event, dropped_samples;
    uint64_t cooldown_until_ns;
    unsigned sound_samples;
    int current;
    bool event_active, event_finishing;
} RecCapture;

static inline uint64_t rec_add(uint64_t x, uint64_t n)
{
    return x > UINT64_MAX - n ? UINT64_MAX : x + n;
}

/* The processing worker is the only writer. A sealed buffer moves to a
 * read-only loan. No buffer is reused until the owner has returned it. */
int rec_capture_init(RecCapture *c, unsigned samples, unsigned holdoff_ms);
void rec_capture_destroy(RecCapture *c);
void rec_capture_gap(RecCapture *c, bool capacity);
void rec_capture_feed(RecCapture *c, const SensePcmFrame *frame);
void rec_capture_pump(RecCapture *c);
RecSegment *rec_capture_take(RecCapture *c);
void rec_capture_release(RecCapture *c, RecSegment *s);
