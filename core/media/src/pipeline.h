// SPDX-License-Identifier: MIT
#pragma once
#include "encoder.h"
#include "xiaotai/media.h"
#include "xiaotai/port/os.h"

#ifndef XIAOTAI_DEVICE_PLAYOUT
#define XIAOTAI_DEVICE_PLAYOUT 0
#endif
#if XIAOTAI_DEVICE_PLAYOUT
#include "../stream/device_playout.h"
enum { PACKET_CLOCK_WORDS = 4 };
#else
enum { PACKET_CLOCK_WORDS = 0 };
#endif

enum { PLAY_DEPTH = 8, PRIME_BYTES = XIAOTAI_PCMA_RATE_HZ * 320 / 1000, PACKET_END = 256 };

/* Burst playback queue, in PCMA bytes; each takes a 16-bit slot. Without
 * external RAM 20 s (320000 bytes in one block) can never be allocated.
 * 400 ms is the floor there: each AI answer starts with a burst, and 200 ms
 * lost its first syllable on a real board (issue #422). */
enum { BURST_BYTES_EXTERNAL = XIAOTAI_PCMA_RATE_HZ * 20, BURST_BYTES_INTERNAL = XIAOTAI_PCMA_RATE_HZ * 400 / 1000 };

static inline void media_add(uint64_t *counter, uint64_t n)
{
    *counter = UINT64_MAX - *counter < n ? UINT64_MAX : *counter + n;
}

typedef struct expected {
    struct expected *next;
    size_t size;
    bool key;
    uint8_t bytes[];
} expected_t;

/* Charge the complete allocation, including the queue node. Subtract
 * before adding so even an unrepresentable allocation cannot wrap. */
static inline bool media_copy_fits(xiaotai_frame_kind_t kind, size_t frames, size_t used, size_t payload)
{
    const bool audio = kind == XIAOTAI_FRAME_AUDIO;
    const size_t limit = audio ? 64U * 1024U : 256U * 1024U;
    return frames < (audio ? 256U : 8U) && used <= limit - sizeof(expected_t) &&
           payload <= limit - sizeof(expected_t) - used;
}

typedef struct {
    uint64_t low;
    uint32_t high;
} media_energy_t;
typedef struct {
    xiaotai_media_frame_t frame;
    bool ready, busy, copying;
    xiaotai_loopback_result_t *result;
    expected_t *first, *last;
    size_t pending_frames, pending_bytes;
    xiaotai_task_t caller;
} media_lane_t;

typedef struct {
    uint8_t data[XIAOTAI_PCMA_DOWN_MAX];
    size_t size;
} audio_packet_t;

/* Optional media-local decoder/display bridge. query is read-only and
 * confirms a pair only when both codecs can run together. submit copies
 * before return without waiting. close drains and releases all storage. */
typedef struct {
    bool (*query)(xiaotai_video_mode_t up, xiaotai_video_mode_t down);
    xiaotai_media_status_t (*open)(xiaotai_video_mode_t down);
    xiaotai_frame_result_t (*submit)(const xiaotai_media_frame_t *);
    xiaotai_err_t (*close)(void);
} media_decoder_ops_t;
const media_decoder_ops_t *media_decoder(void);

typedef struct {
    const media_decoder_ops_t *decoder;
    uint64_t generation;
    xiaotai_media_config_t cfg;
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    struct stream_io *stream;
    xiaotai_media_audio_pair_t formats;
#endif
    enum { PREPARED, STARTING, RUNNING, STOPPING } phase;
    media_lane_t lanes[2];
    bool io, timeout;
    int64_t deadline;
    unsigned workers;

    const xiaotai_audio_input_t *mic;
    const xiaotai_audio_output_t *speaker;
    struct media_aec *aec;
    unsigned slot, reference, epoch;
    bool park_input, launching, capturing, sampling_overruns, park_output, writing;
    int16_t *input, *output;
    uint8_t encoded[XIAOTAI_PCMA_UP_BYTES];
    /* One end marker per sample preserves arbitrary packet boundaries. */
#if XIAOTAI_DEVICE_PLAYOUT
    DevicePlayout playout;
#endif
    uint16_t *queue;
    unsigned capacity, queued;
    int64_t prime_deadline;
    bool flush_pending;
    xiaotai_playback_policy_t policy;
    xiaotai_h264_profile_t profile;
    xiaotai_media_diagnostics_t diag;
    media_energy_t input_energy, decoded_energy;
    bool finalized;
    unsigned head, count;
    bool mic_open, speaker_open, enabled;
    unsigned volume;
    bool muted, output_dirty;

    const xiaotai_camera_t *camera;
    const media_encoder_ops_t *ops;
    media_encoder_t *encoder;
    xiaotai_camera_mode_t mode;
    bool key, video_starting, submitting;
    xiaotai_media_status_t video_status;
} media_session_t;

/* One device lock guards phase, queues, worker counts and callback identities.
 * Never hold it over device operations, allocations, waits or callbacks.
 * Free retired diagnostic copies before unlocking to enforce the byte cap. */
void media_lock(void);
void media_unlock(void);
void media_pause_locked(void);
xiaotai_media_status_t media_error(xiaotai_err_t err);
xiaotai_media_status_t media_spawn(media_session_t *s, const char *name, xiaotai_task_fn_t fn);
void media_finished(media_session_t *s);
void media_fault(media_session_t *s);
xiaotai_media_status_t media_audio_prepare(media_session_t *s);
xiaotai_media_status_t media_audio_start(media_session_t *s);
xiaotai_media_status_t media_refresh_capture_locked(media_session_t *s);
void media_audio_close(media_session_t *s);
xiaotai_media_status_t media_video_prepare(media_session_t *s);
void media_camera_task(void *arg);
xiaotai_frame_result_t media_video_submit_locked(media_session_t *s, const xiaotai_media_frame_t *frame);
