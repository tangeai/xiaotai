// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/media_audio_format.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ④a <-> ④b. One complete encoded frame per call. */
#define XIAOTAI_PCMA_RATE_HZ 8000U
#define XIAOTAI_PCMA_UP_BYTES 160U /* 20 ms */
#define XIAOTAI_PCMA_DOWN_MAX 320U /* 40 ms */
#define XIAOTAI_ALAW_16K_UP_BYTES 320U     /* 20 ms, one byte per sample */
#define XIAOTAI_OPUS_16K_DOWN_SAMPLES 320U /* decoded samples, not encoded bytes */
/* Separately negotiated directions. All counts are decoded mono samples,
 * never packet lengths. No change to the fixed ALAW/OPUS pair above. */
#define XIAOTAI_OPUS_16K_DUPLEX_UP_SAMPLES 320U
#define XIAOTAI_OPUS_16K_PACKET_MAX_SAMPLES 1920U

typedef enum {
    XIAOTAI_FRAME_AUDIO,
    XIAOTAI_FRAME_VIDEO
} xiaotai_frame_kind_t;

typedef enum {
    XIAOTAI_FRAME_PCMA,  /* mono G.711 A-law, one byte per sample */
    XIAOTAI_FRAME_H264,  /* one Annex B access unit, key = IDR with SPS/PPS */
    XIAOTAI_FRAME_MJPEG, /* one complete JPEG, always key */
    XIAOTAI_FRAME_ALAW_16K = 3, /* mono A-law uplink */
    XIAOTAI_FRAME_OPUS_16K = 4, /* mono Opus, downlink in the standard pair */
    XIAOTAI_FRAME_H265 = 5     /* one Annex B access unit, key = IRAP/IDR with VPS/SPS/PPS */
} xiaotai_frame_format_t;

typedef struct {
    xiaotai_frame_format_t format; /* video: H264, MJPEG or reserved H265 */
    const uint8_t *data;           /* non-null, read only */
    size_t size;                   /* bytes, positive; PCMA downlink 1..320 */
    uint32_t timestamp_ms;         /* source monotonic milliseconds modulo 2^32 */
    bool key;                      /* false for audio */
} xiaotai_media_frame_t;

typedef enum {
    XIAOTAI_FRAME_OK = 0,    /* accepted in full */
    XIAOTAI_FRAME_INVALID,   /* null, bad kind, format, metadata or size */
    XIAOTAI_FRAME_INACTIVE,  /* stale generation, stopped, gated or disabled */
    XIAOTAI_FRAME_AGAIN,     /* empty source, busy endpoint or full sink */
    XIAOTAI_FRAME_FAILED     /* processing or delivery fault */
} xiaotai_frame_result_t;

/* Optional ④a -> ④b packet adapter for device playout. Only this input
 * accepts an independent 8 kHz mono A-law packet larger than a frame.
 * The take/submit limits and the legacy transport path remain unchanged. */
#define XIAOTAI_PCMA_DOWN_PACKET_MAX 8192U
typedef xiaotai_frame_result_t (*xiaotai_pcma_slice_sink_t)(void *context,
                                                            const xiaotai_media_frame_t *slice);

/* Run synchronously on the receiving task, once per packet. No allocation,
 * blocking, session access or state shared across calls. Independent calls
 * may overlap. Null data/sink or size outside 1..DOWN_PACKET_MAX returns
 * FRAME_INVALID without callbacks. Pass the caller's context (possibly null)
 * unchanged. Neither input nor context is retained.
 *
 * Emit consecutive FRAME_PCMA slices (key=false) of DOWN_MAX bytes except
 * for a possibly shorter final slice, without padding or carrying a tail.
 * Each timestamp is timestamp_ms + floor(byte_offset / 8) modulo 2^32.
 * The sink must copy borrowed bytes before returning and must not block.
 * Return FRAME_OK after all slices, or stop at the first rejection and
 * propagate its result. Earlier accepted slices stand. The caller tracks
 * acceptance in context for wakeup and must not retry the whole packet. */
xiaotai_frame_result_t xiaotai_media_split_pcma_downlink(const uint8_t *data, size_t size,
                                                         uint32_t timestamp_ms,
                                                         xiaotai_pcma_slice_sink_t sink, void *context);

/* Match the exact tag for this generation and direction. PCMA/PCMA uses
 * FRAME_PCMA both ways (160 bytes up, 1..320 down). ALAW/OPUS uses
 * FRAME_ALAW_16K up (exactly 320 bytes) and FRAME_OPUS_16K down (one
 * nonempty variable-size packet decoding to 20 ms). Reject wrong tags,
 * direction or invalid sizes with FRAME_INVALID before queueing. Never
 * infer a format from length. The decoder checks the decoded duration.
 *
 * Only when both endpoints explicitly agree before starting a generation,
 * UP_OPUS_16K selects one 20 ms mono FRAME_OPUS_16K packet per take,
 * DOWN_OPUS_16K_PACKET selects one complete FRAME_OPUS_16K packet up to
 * 120 ms per submit. The two standard pairs above never imply this mode.
 * No new frame tags, ownership rules or generation transitions. */

/* Pass the nonzero generation bound at stream setup, never retag late work.
 * Only running streams accept frames. One task per direction per kind,
 * different lanes may overlap. No interrupts, blocking I/O or reentry from
 * sinks. Calls never wait for capacity or data. Descriptors and bytes belong
 * to the producer until return; consumers must copy before returning if
 * retaining anything. No partial acceptance or implicit retry. */
typedef xiaotai_frame_result_t (*xiaotai_frame_sink_t)(uint64_t generation,
                                                        const xiaotai_media_frame_t *frame);

/* Uplink: invoke sink synchronously on the polling task at most once for
 * the next frame of kind. Return its result and retire that frame even on
 * rejection. If no callback ran, nothing was consumed. After losing H.264
 * output resume at a key frame. First H.264 output must also be key. */
xiaotai_frame_result_t xiaotai_media_take(uint64_t generation, xiaotai_frame_kind_t kind,
                                          xiaotai_frame_sink_t sink);

/* Downlink: copy encoded audio or video for decoding. Video must match
 * down_video independently of uplink. With down_video OFF only diagnostic
 * loopback may accept matching uplink video for validation. On failure caller retains the whole frame and may
 * retry AGAIN only while current, or drop it. */
xiaotai_frame_result_t xiaotai_media_submit(uint64_t generation, const xiaotai_media_frame_t *frame);

#ifdef __cplusplus
}
#endif
