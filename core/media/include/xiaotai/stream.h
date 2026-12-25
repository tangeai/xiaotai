// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Single controller. The capture observer is used for local analysis only.
 * Copy a bounded amount and return. All expensive work runs off this callback. */
typedef struct {
    const int16_t *pcm;
    uint64_t pts_us;
    uint32_t sequence, generation;
    float db;
    int event, loud, event_error;
    bool playing;
} xt_pcm_observation_t;
typedef struct {
    uint32_t generation;
    int volume;
    /* Fixed for this generation. opus selects mono Opus for AI (20 ms
     * up, one packet up to 120 ms down). Otherwise send PCMA. Enable
     * optional Opus reception only for a compatible service profile. */
    bool send_audio, camera, four_three, opus, buffered, boost;
    bool opus_downlink;
    void (*observe)(const xt_pcm_observation_t *observation);
} xt_stream_config_t;

typedef enum {
    XT_STREAM_IDLE, XT_STREAM_STARTING, XT_STREAM_READY, XT_STREAM_STOPPING, XT_STREAM_FAILED
} xt_stream_phase_t;
int xt_stream_init(void);
void xt_stream_shutdown(void);
int xt_stream_begin(const xt_stream_config_t *config);
xt_stream_phase_t xt_stream_phase(void);
int xt_stream_error(void);
void xt_stream_end(uint32_t generation);
void xt_stream_publish(uint32_t generation, bool audio, bool video);
/* True only after the encoder worker has closed the camera for this
 * generation and acknowledged the most recent video-publish gate. */
bool xt_stream_camera_idle(uint32_t generation);
void xt_stream_key(uint32_t generation);
void xt_stream_volume(int percent);
int xt_stream_privacy(uint32_t generation, bool mic_muted, bool camera_muted);
int xt_stream_prompt(uint32_t generation, const int16_t *pcm, size_t samples);
void xt_stream_round_begin(uint32_t generation);
void xt_stream_round_end(uint32_t generation);
void xt_stream_interrupt(uint32_t generation);
bool xt_stream_drained(uint32_t generation);

#ifdef __cplusplus
}
#endif
