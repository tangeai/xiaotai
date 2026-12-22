#ifndef XIAOTAI_AUDIO_H
#define XIAOTAI_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai_pcm_stream.h"

/* Remote-view/call/VoIP use A-law/8 kHz; AI uplink uses A-law/16 kHz,
 * downlink Opus/16 kHz. All frames are 20 ms. */

typedef enum {
    XIAOTAI_AUDIO_CODEC_ALAW_8K = 0,
    XIAOTAI_AUDIO_CODEC_OPUS_16K,
    XIAOTAI_AUDIO_CODEC_ALAW_16K,
} xiaotai_audio_codec_t;

typedef int (*xiaotai_audio_uplink_fn)(const uint8_t *alaw,
                                       size_t size,
                                       uint32_t timestamp_ms,
                                       void *context);

/** Start full-duplex board audio. The callback runs on the microphone task. */
int xiaotai_audio_start(xiaotai_audio_codec_t codec,
                        xiaotai_audio_uplink_fn uplink, void *context);

#ifdef XIAOTAI_WECHAT_ANS
/** Both directions remain G.711 A-law/8k. Local ansA and DAC run at 16k. */
int xiaotai_audio_start_wechat(xiaotai_audio_uplink_fn uplink, void *context);
#endif

/** Configure independent wire directions. Supports symmetric profiles and
 * A-law/16k uplink + Opus/16k downlink; hardware/AEC/NS/AGC remain 16k for AI. */
int xiaotai_audio_start_duplex(xiaotai_audio_codec_t uplink_codec,
                               xiaotai_audio_codec_t downlink_codec,
                               xiaotai_audio_uplink_fn uplink, void *context);

/**
 * Queue received G.711 A-law without blocking the TiRTC callback.
 * Returns the number of bytes accepted, or a negative error code.
 */
int xiaotai_audio_play_alaw(const uint8_t *data, size_t size);
/* Same admission path; timestamp is observed only by the RAM blackbox. */
int xiaotai_audio_play_alaw_timestamped(const uint8_t *data, size_t size, uint32_t media_ts);
int xiaotai_audio_play_opus(const uint8_t *data, size_t size, uint32_t timestamp_ms, uint8_t stream);
/** Current-session control/media workers: begin(false) or release tail(true).
 * End does not reject late audio; the next explicit round start clears it. */
void xiaotai_audio_playback_boundary(bool ended);

int xiaotai_audio_stop(void);
bool xiaotai_audio_running(void);
bool xiaotai_audio_output_fault(void);
/** Free-physical-page floor that media traffic must respect right now: the idle
 * reserve while nothing is playing, the much lower session emergency floor while
 * a media session owns the pipeline. Both the Wi-Fi RX gate and the uplink
 * backpressure gate use this instead of a single idle-tuned watermark. */
uint32_t xiaotai_audio_media_physical_floor(void);
/** Build 73 diagnostic: 200 ms page/heap sample from a media task. */
void xiaotai_audio_trace_memory(const char *who);
/** Floor for the uplink gate. It allocates no pages, so it stays far below the
 * receive floor: voice must keep flowing while the receive side throttles. */
uint32_t xiaotai_audio_uplink_physical_floor(void);
/** Companion floor for the small SDK heap that carries both lwIP pbufs and the
 * media allocations. Same session awareness, same reason. */
size_t xiaotai_audio_media_sdk_heap_floor(void);
/** True after queued playback is empty and no downlink arrived during quiet_ms. */
bool xiaotai_audio_playback_is_drained(uint32_t quiet_ms);
/** Device time of the last accepted downlink frame, or 0 before the first one.
 * This is remote-authored traffic, so it is valid session-liveness evidence. */
uint32_t xiaotai_audio_last_downlink_ms(void);
/** Seven 0..7 dot-column heights from fresh AI playback PCM; zero when idle. */
uint32_t xiaotai_audio_playback_columns(void);
/** Log the bounded AI receive queue and estimated playback tail. */
void xiaotai_audio_log_playback_status(const char *stage);
#if XIAOTAI_NET_DIAG
/** Capture one immutable network sample; control publishes six numbered lines. */
void xiaotai_audio_netdiag_log(void);
#endif
/** Retry publication of the latched first-downlink memory sample. */
void xiaotai_audio_diag_poll(void);

/** Runtime product controls. Values are retained across audio restarts. */
void xiaotai_audio_set_volume(unsigned level);
unsigned xiaotai_audio_volume(void);
void xiaotai_audio_set_speaker_muted(bool muted);
void xiaotai_audio_set_microphone_muted(bool muted);
/** Set persistent 1..5 capture sensitivity; returns a board adapter status. */
int xiaotai_audio_set_microphone_sensitivity(unsigned sensitivity);
void xiaotai_audio_set_uplink_enabled(bool enabled);
bool xiaotai_audio_uplink_enabled(void);

/**
 * Play server-generated 8 kHz mono signed 16-bit PCM three times.
 * The player takes ownership of the clip on success.
 */
int xiaotai_audio_announce_verification_clip(xiaotai_pcm_clip_t *clip,
                                             size_t sample_count);
/** Preview the selected response once; reject active media and muted output. */
int xiaotai_audio_preview_acknowledgement(bool male);
typedef enum {
    XIAOTAI_CALL_RING_NONE = 0,
    XIAOTAI_CALL_RING_INCOMING,
    XIAOTAI_CALL_RING_OUTGOING,
} xiaotai_call_ring_t;

/** Service from the control task. Uses prompt audio when idle and the existing
 * playback path during media; NONE stops only the ringtone-owned prompt. */
void xiaotai_audio_service_call_ringtone(xiaotai_call_ring_t kind);

/** Read completion without waiting or touching the audio driver. */
bool xiaotai_audio_prompt_result(int *result);
void xiaotai_audio_cancel_prompt(void);

/** Verification PCM ring: allocate/reuse only in the unbound phase. */
int xiaotai_audio_binding_enter(void);
bool xiaotai_audio_prompts_audible(void);
int xiaotai_audio_contact_hint(void);
uint32_t xiaotai_audio_binding_producer_acquire(bool manual);
bool xiaotai_audio_binding_producer_release(uint32_t generation);
/** Non-waiting revocation after the bounded control-lock acquisition.
 * Retry BUSY; cancel keeps the unbound allocation, close ends the phase. */
int xiaotai_audio_binding_cancel(void);
int xiaotai_audio_binding_close(void);
/** Free only after close + producer acknowledgement + pump/DAC quiescence. */
bool xiaotai_audio_binding_cleanup_ready(void);
/** A producer lease pins the ring through HTTP, begin/write/end and close.
 * end's timeout requests abort; it NEVER closes another task's DAC or frees. */
int xiaotai_audio_stream_prompt_begin(uint32_t generation);
int xiaotai_audio_stream_prompt_write(uint32_t generation,
                                    const int16_t *samples, size_t count);
void xiaotai_audio_stream_prompt_end(uint32_t generation);

/** Existing media service drains bounded gate diagnostics outside audio locks. */
void xiaotai_audio_gate_diag_poll(void);
/** 1=first cloud greeting/local prompts (default); 2=all AI TTS. */
int xiaotai_audio_set_echo_gate_mode(unsigned mode);
unsigned xiaotai_audio_echo_gate_mode(void);

#endif
