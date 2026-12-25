// SPDX-License-Identifier: MIT
#pragma once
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

#define XT_NV12_WIDTH 640u
#define XT_NV12_HEIGHT 480u
#define XT_NV12_BYTES (XT_NV12_WIDTH * XT_NV12_HEIGHT * 3u / 2u)

/* The camera combines the sensor and encoder. NV12 is an optional
 * two-plane, tightly packed extension, not a YUYV frame. Endpoint 0.
 * Only the channel owner may use its controls, loans or jobs. */
#define XT_FORMAT_NV12 0x80000001u
const xiaotai_pcm_ops_t *xiaotai_port_pcm(void);
const xiaotai_camera_ops_t *xiaotai_port_camera(void);

int xt_av_recover(void);
int xt_av_volume(void);
xiaotai_err_t xt_av_set_volume(unsigned percent);
void xt_av_flush(void);
void xt_pcm_output_mode(int boost, unsigned timeout_ms);
void xt_pcm_detect(int enabled);
void xt_pcm_capture_info(xt_audio_meta_t *meta);
int xt_camera_portrait(void);
void xt_camera_request_key(void);
int xt_camera_frame_key(void);

#ifdef __cplusplus
}
#endif
