// SPDX-License-Identifier: MIT
#pragma once
#include "encoder.h"
#include "../sense/speech.h"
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
enum {
    BURST_PRIME_BYTES = XIAOTAI_PCMA_RATE_HZ * 60 / 1000,     /* 480 B = 60 ms (3 x 20 ms) */
    BURST_PRIME_TIMEOUT_US = 60000,                           /* 60 ms max startup wait */
    BURST_FADE_SAMPLES = XIAOTAI_MEDIA_BOARD_RATE * 5 / 1000, /* 80 samples = 5 ms @ 16 kHz */
    BURST_IDLE_GRACE_US = 20000,                              /* 20 ms grace past DMA tail before idle reset */
};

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
    xiaotai_frame_result_t delivery; /* Synchronous sink result, valid after busy clears. */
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
    /* Only the device owner replaces the asset. Rendering pins the mix
     * until a hardware write returns. */
    uint64_t prompt, completed;
    unsigned gap_ms;
    uint64_t gap_left, pending_gap;
    bool wrapped;
    size_t position, pending_position;
    bool mixing, mix_busy;
    uint32_t prompt_id;
    RecSpeechAudio audio;
    /* Bind the resampler with the loan. A session without a prompt needs
     * neither the WAV loader nor the embedded assets. */
    size_t (*read)(const RecSpeechAudio *, size_t, int16_t *, size_t);
} media_mix_t;

/* One press, scoped to the session. Absolute media-clock timestamps in us.
 * Zero means the stage was never reached before release. */
typedef struct {
    int64_t request, gate, sample, pcma;
    uint64_t overrun_base, replaced, pinned;
    unsigned attempt;
} media_ptt_t;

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
    uint8_t capture_limit;
#if !defined(XIAOTAI_MEDIA_STREAM_IO) || !XIAOTAI_MEDIA_STREAM_IO
    bool shared_ptt;
    media_ptt_t ptt;
#endif
    unsigned settle_remaining; /* successful reads left on this device clock */
    bool park_input, launching, resuming, capturing, sampling_overruns, park_output, writing;
    int16_t *input, *output;
    unsigned capture_head, capture_count;
    /* One end marker per sample preserves arbitrary packet boundaries. */
#if XIAOTAI_DEVICE_PLAYOUT
    DevicePlayout playout;
#endif
    uint16_t *queue;
    unsigned capacity, queued;
    int64_t prime_deadline;
    bool flush_pending;
    bool playback_started; /* Only the output worker observes and rearms the first write. */
    uint32_t playback_underruns, playback_overflows;
    xiaotai_playback_policy_t policy;
    xiaotai_h264_profile_t profile;
    xiaotai_media_diagnostics_t diag;
    media_energy_t input_energy, decoded_energy;
    bool finalized;
    unsigned head, count;
    bool mic_open, speaker_open, enabled;
    unsigned volume;
    bool muted, output_dirty;
    media_mix_t mix;

    const xiaotai_camera_t *camera;
    const media_encoder_ops_t *ops;
    media_encoder_t *encoder;
    xiaotai_camera_mode_t mode;
    bool key, video_starting, submitting;
    bool video_off, camera_worker, inputs_changing, inputs_io, silence;
    xiaotai_media_status_t video_status;
    /* One allocation with the session. The head stays pinned until its
     * synchronous sink returns. Only initially listening duplex audio
     * reserves the extra five PCMA slots (5 x 164 bytes). */
    struct {
        uint8_t bytes[XIAOTAI_PCMA_UP_BYTES];
        uint32_t stamp;
    } capture_frames[];
} media_session_t;

/* With the media lock held, revoke all queued blocks but keep an admitted
 * sink's bytes and descriptor intact until it returns. */
static inline unsigned media_clear_capture_locked(media_session_t *s)
{
    media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_AUDIO];
    const unsigned pending = s->capture_count - (unsigned)lane->busy;
    s->capture_count = (unsigned)lane->busy;
    lane->ready = false;
    return pending;
}

static inline void media_pop_capture_locked(media_session_t *s)
{
    s->capture_head = (s->capture_head + 1U) % s->capture_limit;
    --s->capture_count;
}

/* One device lock guards phase, queues, worker counts and callback identities.
 * Never hold it over device operations, allocations, waits or callbacks.
 * Free retired diagnostic copies before unlocking to enforce the byte cap. */
void media_lock(void);
void media_unlock(void);
/* Separate binary signals prevent one worker from consuming another's stop.
 * Locked waits always recheck the caller's predicate after reacquisition. */
typedef enum {
    MEDIA_INPUT, MEDIA_OUTPUT, MEDIA_CAMERA, MEDIA_CONTROL, MEDIA_SWITCH,
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
    MEDIA_CAPTURE_DRAIN,
#endif
    MEDIA_WAKES
} media_wake_t;
void media_wake(media_wake_t lane);
void media_wait_locked(media_wake_t lane, uint32_t ms);
void media_pause_locked(void);
#if defined(XIAOTAI_MEDIA_STREAM_IO) && XIAOTAI_MEDIA_STREAM_IO
void media_stream_quiesce_locked(media_session_t *s);
#endif
xiaotai_media_status_t media_error(xiaotai_err_t err);
xiaotai_media_status_t media_spawn(media_session_t *s, const char *name, xiaotai_task_fn_t fn);
void media_finished(media_session_t *s);
void media_fault(media_session_t *s);
xiaotai_media_status_t media_audio_prepare(media_session_t *s);
xiaotai_media_status_t media_audio_start(media_session_t *s);
xiaotai_media_status_t media_refresh_capture_locked(media_session_t *s);
void media_audio_close(media_session_t *s);
void media_playback_written(media_session_t *s, const int16_t *pcm, size_t samples);
xiaotai_media_status_t media_video_prepare(media_session_t *s);
void media_camera_task(void *arg);
xiaotai_frame_result_t media_video_submit_locked(media_session_t *s, const xiaotai_media_frame_t *frame);

/* Prompt and session control share one lock. */
xiaotai_media_status_t xt_stream_lock(media_session_t **session);
unsigned media_gain_locked(void);
bool media_prompt_busy_locked(void);
void media_prompt_reserve_locked(bool reserved);
xiaotai_media_status_t xt_pending_close(void);
bool xt_output_terminal(void);
xiaotai_err_t xt_output_open(const xiaotai_audio_output_t *speaker);
xiaotai_err_t xt_output_close(const xiaotai_audio_output_t *speaker);
bool xt_mix_block(media_mix_t *s, int16_t *pcm, unsigned count);
void xt_mix_done(media_mix_t *s, bool ok);
void xt_mix_stop_locked(media_mix_t *s);
