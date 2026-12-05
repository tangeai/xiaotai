#ifndef RV1106_MEDIA_H
#define RV1106_MEDIA_H
#include "device_adapter.h"
int rv1106_media_install(DeviceAdapterV1 *adapter);
/* Root-only; requires no active media owner. Returns 0 or a negative errno. */
int rv1106_media_recover(void);
void rv1106_media_shutdown(void);
/* App settings worker; safe during a session. Values are 0..100. */
int rv1106_media_set_volume(int percent);
int rv1106_media_get_volume(void);
/* AI-intent worker only: prepare the current AI lease's existing audio path
 * before network downlink arrives. May initialize the same duplex/VQE graph
 * used by AI; never sends microphone packets or opens another SDK session.
 * No SDK/LVGL/PCM callback calls. -EAGAIN is transient lifecycle contention;
 * -ESTALE rejects an old/different lease. Success is idempotent per lease. */
int rv1106_media_prepare_playback(DeviceBusiness business,uint64_t generation);
/* Private application API: never changes DeviceAdapterV1. Call control methods
 * from an application worker, not LVGL/SDK/MQTT callbacks. */
#define RV1106_PCM_SAMPLES 320u
typedef enum {
    RV1106_ACTIVITY_UNKNOWN=0, RV1106_ACTIVITY_QUIET, RV1106_ACTIVITY_SOUND
} Rv1106AudioActivity;
typedef enum {
    RV1106_LISTEN_OFF=0, RV1106_LISTEN_WARMUP, RV1106_LISTEN_READY,
    RV1106_LISTEN_BUSINESS, RV1106_LISTEN_PLAYBACK, RV1106_LISTEN_MUTED,
    RV1106_LISTEN_ERROR
} Rv1106ListenState;
typedef struct {
    uint64_t capture_epoch, sample_start, monotonic_ns;
    unsigned sample_count; /* 320 for PCM, 0 for an invalidation/state event. */
    Rv1106AudioActivity activity;
    Rv1106ListenState state;
    int aed_event, aed_loud, aed_error;
    float aed_db, rms_dbfs;
    int16_t pcm[RV1106_PCM_SAMPLES]; /* real VQE mono S16LE/16000, borrowed. */
} Rv1106PcmFrame;
typedef void (*Rv1106PcmObserver)(void *context,const Rv1106PcmFrame *frame);
typedef struct {
    uint64_t capture_epoch, samples, frames, discontinuities;
    Rv1106ListenState state;
    int enabled, audio_running, aed_ready, automatic_supported, error;
} Rv1106ListenSnapshot;
/* Observer must only bounded-copy; no network, media calls or long waits. It
 * runs without the lifecycle lock. Disable invalidates immediately and waits
 * for any observer in flight before returning; its context can then be freed. */
int rv1106_media_listen_set(int enabled,Rv1106PcmObserver observer,void *context);
int rv1106_media_listen_snapshot(Rv1106ListenSnapshot *out);
/* Application announcements reuse the existing monitor audio owner. No device
 * capture is opened by this API. Tokens are invalidated by calls and cancel.
 * PCM is mono signed 16-bit/16kHz, at most 320 samples per nonblocking write. */
int rv1106_media_prompt_begin(uint64_t *token);
int rv1106_media_prompt_write(uint64_t token,const int16_t *pcm,size_t samples);
int rv1106_media_prompt_end(uint64_t token);
void rv1106_media_prompt_cancel(uint64_t token);
#define RV1106_MUTE_MICROPHONE 1u
#define RV1106_MUTE_CAMERA 2u
typedef struct {
    unsigned business;
    uint64_t media_generation;
    int microphone_muted, camera_muted;
} Rv1106MuteSnapshot;
/* Exact business/session token; stale queued UI commands return -ESTALE.
 * Applies only selected bits. Every acquire/release clears session mute. */
int rv1106_media_set_mute(unsigned business,uint64_t media_generation,
                          unsigned mask,int muted);
int rv1106_media_mute_snapshot(Rv1106MuteSnapshot *out);
typedef struct {
    unsigned business;
    uint64_t generation, epoch, reset_mono_ms, reset_mono_ns;
    uint32_t submitted_end_ms, consumed_end_ms, queued_ms;
    int valid;
} Rv1106PlaybackClock;
/* Nonblocking snapshot of successful AO delivery, accounting for the AO frame
 * queue in 20ms units. It is a sentence-level playback estimate, not a DAC or
 * phoneme clock. Returns -EAGAIN while the media owner/worker is changing it. */
int rv1106_media_playback_clock(Rv1106PlaybackClock *out);
#endif
