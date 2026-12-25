// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/chip.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/camera.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Optional integrated full-duplex PCM / hardware video peripheral. No SDK
 * types cross the port. The controller opens/closes after its workers leave.
 * PCM and AVC each have one reader. 16 kHz mono, signed 16-bit. */
typedef struct {
    uint64_t pts_us;
    size_t samples;
    int event, loud, event_error;
    float db;
} xt_audio_meta_t;

/* The camera combines the sensor and encoder. NV12 is an optional
 * two-plane, tightly packed extension, not a YUYV frame. Endpoint 0.
 * Only the channel owner may use its controls, loans or jobs. */
#define XT_FORMAT_NV12 0x80000001u
/* Board glue injects this immutable v1 provider via xiaotai_chip_query_t.
 * Missing endpoints return NULL. Querying a capability never opens it. */
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

/* Called before opening any stream to recover an interrupted handover.
 * Returns zero or a negative errno. Volume is a shared 0..100 percentage.
 * Flush discards pending output on the playback owner. */
int xt_av_recover(void);
int xt_av_volume(void);
xiaotai_err_t xt_av_set_volume(unsigned percent);
void xt_av_flush(void);
/* Playback wait budget in milliseconds, capped at 100. Capture metadata
 * copies the most recent block on its reader before the next read. */
void xt_pcm_output_mode(int boost, unsigned timeout_ms);
void xt_pcm_detect(int enabled);
void xt_pcm_capture_info(xt_audio_meta_t *meta);
/* On the camera owner, request a keyframe for the next encode. The key
 * flag describes the current borrowed access unit only. */
int xt_camera_portrait(void);
void xt_camera_request_key(void);
int xt_camera_frame_key(void);

#ifdef __cplusplus
}
#endif
