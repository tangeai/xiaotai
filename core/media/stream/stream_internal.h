// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/stream.h"
#include "xiaotai/integrated_av.h"
#include "xiaotai/port/worker.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/media.h"
#include "queue_policy.h"
#include <errno.h>
#include <opus/opus.h>
#include <stdatomic.h>
#include <string.h>

enum { PCM_COUNT = 320, AUDIO_MAX = 1500, VIDEO_MAX = 2 * 1024 * 1024, PLAYOUT_MS = 640 };
enum { PCMA, OPUS, RAW };
typedef struct {
    const uint8_t *data;
    size_t size;
    uint32_t generation, timestamp_ms;
    bool key, opus;
} xt_stream_packet_t;
typedef struct {
    uint8_t data[AUDIO_MAX];
    unsigned size, format, ticket, stamp, samples;
} AudioBlock;

typedef struct {
    xt_worker_t *controller, *capture, *playback, *video;
    xt_stream_config_t cfg; /* immutable until the controller confirms release */
    const xiaotai_audio_input_t *mic;
    const xiaotai_audio_output_t *speaker;
    const xiaotai_camera_t *camera;
    OpusEncoder *encoder;
    OpusDecoder *decoder;
    atomic_uint phase, volume, lanes;
    bool need_key; /* only the video consumer writes this while admitted */
    atomic_int error;
    atomic_bool stopped, quit, key;
    /* A monotonic revision also covers a quick mute/unmute between reads. */
    atomic_uint audio_gate, video_gate, camera_off_ack;
    bool mic_open, speaker_open;
    atomic_uint audio_written, audio_read;
    AudioBlock audio_tx[XIAOTAI_UPLINK_SLOTS];
    atomic_bool video_ready;
    unsigned video_ticket;
    xt_stream_packet_t image;
    uint8_t *picture;
    atomic_uint rx_written, rx_read, rx_samples, round, applied, dac_tail_ms;
    atomic_bool round_ended, playing;
    AudioBlock audio_rx[XIAOTAI_AI_PACKET_CAPACITY];
    xiaotai_signal_t work, rx_work;
} Stream;

enum { SEND = 1u, PRIVATE = 2u, REVISION = 4u };
static inline uint32_t tick(void) { return (uint32_t)(xiaotai_time_us() / 1000); }
static inline void stream_fail(Stream *s, int rc)
{
    int expected = 0;
    atomic_compare_exchange_strong(&s->error, &expected, rc ? rc : -EIO);
    atomic_store(&s->stopped, true);
    xiaotai_signal_give(&s->work);
}
void xt_pcm_capture(void *ctx);
void xt_pcm_playback(void *ctx);
void xt_h264_capture(void *ctx);
