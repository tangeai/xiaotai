// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ② -> ④b. One device pipeline owned by the assembly for its lifetime.
 * One control task serializes synchronous calls outside interrupts and frame
 * callbacks. No business callbacks. Runtime faults and levels use events
 * tagged with the generation. No pointer survives a control call. */
typedef enum {
    XIAOTAI_MEDIA_OK = 0,
    XIAOTAI_MEDIA_INVALID,     /* null, out of range or inconsistent configuration */
    XIAOTAI_MEDIA_STATE,       /* wrong phase or stale generation */
    XIAOTAI_MEDIA_BUSY,        /* resource occupied, retry later */
    XIAOTAI_MEDIA_UNSUPPORTED, /* missing capability or prompt */
    XIAOTAI_MEDIA_NO_MEMORY,
    XIAOTAI_MEDIA_IO,          /* device or codec failure */
    XIAOTAI_MEDIA_TIMEOUT      /* stop discarded pending playback */
} xiaotai_media_status_t;

typedef enum {
    XIAOTAI_VIDEO_OFF = 0,
    XIAOTAI_VIDEO_H264,
    XIAOTAI_VIDEO_MJPEG
} xiaotai_video_mode_t;

typedef struct {
    bool capture;         /* reserve microphone, initially gated by transmit */
    bool transmit;        /* requires capture */
    bool decode_audio;    /* accept incoming audio */
    bool playback;        /* requires decode_audio, false for silent checks */
    xiaotai_video_mode_t video; /* camera uplink, also permits diagnostic loopback */
} xiaotai_media_config_t;

/* Idle -> prepared. Caller supplies a strictly increasing nonzero generation
 * per attempt, shared with the frame endpoint. Require capture, decode_audio
 * or video. Copy config, reserve resources and warm codecs without publishing
 * frames. Failure releases partial acquisition. All subsequent stream calls
 * require the active generation. Errors preserve phase except as noted below. */
xiaotai_media_status_t xiaotai_media_prepare(uint64_t generation, const xiaotai_media_config_t *config);

/* Prepared -> running. Reset filters, open selected paths and enable frame
 * exchange. Failure rolls back to prepared. Device audio is mono signed
 * 16-bit PCM at 16000 Hz after channel selection, 320 samples per block. */
xiaotai_media_status_t xiaotai_media_start(uint64_t generation);

/* Running with capture. Gate publication only. Closing discards pending
 * microphone frames and waits for the active audio sink to return. Reopening
 * begins with fresh samples. Repeating the current setting succeeds. */
xiaotai_media_status_t xiaotai_media_set_capture(uint64_t generation, bool transmit);

/* Running with H.264. Coalesce requests for the next encoded key frame. */
xiaotai_media_status_t xiaotai_media_request_key(uint64_t generation);

/* Device settings in any phase. Assembly supplies initial level and mute.
 * Clamp to 100 percent. Mute forces zero output but preserves the level.
 * Apply on the output owner before the next block. Read both stored values
 * into distinct non-null outputs on success only. */
xiaotai_media_status_t xiaotai_media_set_output(unsigned percent, bool muted);
xiaotai_media_status_t xiaotai_media_get_output(unsigned *percent, bool *muted);

/* Idle only. Play one nonzero local asset ID to completion under the same
 * output settings, releasing the output before return. No mixing. */
xiaotai_media_status_t xiaotai_media_play_prompt(uint32_t asset_id);

/* Prepared/running -> stopping -> idle. Fence new exchanges, stop sources,
 * join in-flight exchanges, discard uplink, then drain accepted playback for
 * at most drain_ms (zero means immediate discard without timeout). This budget
 * excludes joins and device teardown. Drop any remainder, release resources
 * and invalidate generation before return, even on TIMEOUT or IO (IO wins).
 * A repeat for the last stopped generation while idle succeeds. */
xiaotai_media_status_t xiaotai_media_stop(uint64_t generation, uint32_t drain_ms);

#ifdef __cplusplus
}
#endif
