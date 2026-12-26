// SPDX-License-Identifier: MIT
#pragma once
#include "observation.h"
#include "xiaotai/media_control.h"
#include "xiaotai/hal.h"
#include "device_io.h"
#include "../sense/speech.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/media.h"
#include "audio_queue.h"
#include <errno.h>
#if defined(__has_include)
#if __has_include(<opus/opus.h>)
#include <opus/opus.h>
#else
#include <opus.h>
#endif
#else
#include <opus.h>
#endif
#include "xiaotai/port/atomic.h"
#include <string.h>

enum { PCM_COUNT = 320, VIDEO_MAX = 2 * 1024 * 1024, PLAYOUT_MS = 640 };
enum { PCMA, OPUS, ALAW };

typedef struct stream_io {
    media_session_t *owner;
    OpusEncoder *encoder;
    OpusDecoder *decoder;
    atomic_uint output;
    atomic_bool stopped, key;
    atomic_uint audio_gate, video_gate, camera_ack;
    bool local, ready, canvas_open, camera_changing, flushing;
    bool rx_init, tx_init;
    AudioQueue tx, rx;
    AudioBlock *blocks_tx, *blocks_rx, *loan;
    atomic_bool video_ready;
    unsigned video_ticket;
    xiaotai_media_frame_t image;
    bool need_key;
    uint8_t *picture;
    atomic_uint round, applied, dac_tail_ms;
    unsigned turn, prime_start;
    bool priming;
    atomic_bool round_ended, playing, draining;
    xiaotai_signal_t rx_work, camera_work;
    bool camera_signal, audio_changing;
    /* Only the device owner replaces the asset. Rendering pins the mix
     * until a hardware write returns. */
    uint64_t prompt, completed;
    unsigned gap_ms;
    uint64_t gap_left, pending_gap;
    bool wrapped;
    size_t position, pending_position;
    bool mixing, mix_busy;
    uint32_t prompt_id;
    xiaotai_media_camera_gate_t gate;
    bool observing;
    uint64_t sequence;
} Stream;

enum { OUTPUT_MUTED = 1u << 8 };
static inline unsigned stream_gain(const Stream *s)
{
    unsigned output = atomic_load(&s->output);
    return (output & OUTPUT_MUTED) ? 0 : output;
}

enum { SEND = 1u, PRIVATE = 2u, OBSERVE = 4u, REVISION = 8u };
static inline uint32_t tick(void)
{
    return (uint32_t)(xiaotai_time_us() / 1000);
}
static inline void stream_fail(Stream *s, int rc)
{
    (void)rc;
    media_fault(s->owner);
    atomic_store(&s->stopped, true);
    xiaotai_signal_give(&s->rx_work);
}

void xt_pcm_capture(void *ctx);
void xt_pcm_playback(void *ctx);
bool xt_mix_block(Stream *s, int16_t *pcm, unsigned count);
void xt_mix_done(Stream *s, bool ok);
void xt_mix_stop_locked(Stream *s);
bool xt_drained(const Stream *s);
/* Owned by the camera task. A failed operation retains its exact
 * descriptor and the outstanding steps, including on start rollback. */
typedef struct {
    const xiaotai_camera_t *device;
    xiaotai_camera_frame_t frame;
    bool powered, close_needed, borrowed;
    void *analysis;
    xiaotai_media_status_t (*retire)(void **state);
} CameraLease;
bool xt_camera_close(CameraLease *lease);
bool xt_camera_busy(void);
xiaotai_media_status_t xt_select_camera(media_session_t *s, const xiaotai_camera_t *cam);
void xt_camera_ack(Stream *s, unsigned gate);
bool xt_observer_available(const xiaotai_camera_t *cam);
xiaotai_media_status_t xt_observe(Stream *s, unsigned gate, CameraLease *lease);
xiaotai_media_status_t xt_pending_close(void);
xiaotai_err_t xt_output_close(const xiaotai_audio_output_t *speaker);
