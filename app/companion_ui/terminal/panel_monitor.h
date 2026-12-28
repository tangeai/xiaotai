// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#define APP_RECOGNITION_MAX_RESULTS 8u
#define APP_RECOGNITION_MAX_LABELS 16u
typedef enum {
    APP_RECOGNITION_OFF=0, APP_RECOGNITION_WARMUP,
    APP_RECOGNITION_LISTENING, APP_RECOGNITION_CAPTURING,
    APP_RECOGNITION_TAIL, APP_RECOGNITION_SUSPENDED,
    APP_RECOGNITION_BACKPRESSURE, APP_RECOGNITION_ERROR,
    APP_RECOGNITION_COOLDOWN
} AppRecognitionState;
typedef struct {
    char item_id[65], scheme_name[128];
    char output_mode[24], status[24], speech_status[24];
    int has_result, has_alarm, alarm, speech_ready;
    unsigned label_count;
    char labels[APP_RECOGNITION_MAX_LABELS][128];
    char summary[2048], uncertainty[2048];
} AppRecognitionResult;
typedef struct {
    char request_id[65], status[24];
    uint64_t status_revision, upload_bytes, upload_total;
    int terminal;
    char error[512];
    unsigned result_count;
} AppRecognitionTask;
typedef struct {
    uint64_t revision, binding_epoch;
    AppRecognitionState state;
    int requested_enabled, enabled, runtime_active, configured, bound;
    int config_valid, effective_enabled, text_capable;
    int aed_ready, automatic_supported, bcd_available, detector_error;
    uint64_t config_revision;
    unsigned scheme_count, cap_samples, active_tasks, pending_segments;
    int64_t monthly_limit, used, remaining;
    unsigned preroll_ms, event_ms, tail_remaining_ms, segment_index;
    unsigned cooldown_seconds, cooldown_remaining_ms;
    int speech_enabled, speech_playing, speech_available;
    uint64_t capture_epoch, sample_end, gaps, dropped_samples;
    char device_hint[24], status[192], error[512], trigger[24], event_id[65];
    uint64_t results_revision;
    int has_current_task;
    AppRecognitionTask current_task;
} AppRecognitionSnapshot;
typedef enum {
    APP_WAKEWORD_SENSITIVITY_OFF = 0,
    APP_WAKEWORD_SENSITIVITY_HIGH = 1,
    APP_WAKEWORD_SENSITIVITY_MEDIUM = 2,
    APP_WAKEWORD_SENSITIVITY_LOW = 3
} AppWakewordSensitivity;

typedef enum {
    APP_WAKEWORD_OFF = 0,
    APP_WAKEWORD_WAITING, /* requested; waiting for online/bound/idle audio */
    APP_WAKEWORD_WARMUP,
    APP_WAKEWORD_LISTENING,
    APP_WAKEWORD_COOLDOWN,
    APP_WAKEWORD_ERROR,
    APP_WAKEWORD_STOPPED
} AppWakewordState;

typedef struct {
    int requested, ready, subscribed;
    int sensitivity; /* AppWakewordSensitivity; selected level, including pause. */
    float threshold; /* Single-window gate: HIGH=.70, MEDIUM=.85, LOW=.95; OFF=0. */
    AppWakewordState state;
    int error; /* negative errno; diagnostics only */
    float score;
    float max_score; /* Process-lifetime peak from valid inference results. */
    int pcm_peak; /* Last complete window, original PCM16 amplitude units. */
    uint64_t valid_samples; /* Fresh READY samples admitted to rolling windows. */
    uint64_t inferences, triggered, rejected, gaps;
    uint64_t inference_total_us, inference_max_us; /* features + model + head */
    size_t arena_used, arena_capacity;
} AppWakewordSnapshot;
typedef enum {
    VISION_OFF, VISION_STARTING, VISION_ACTIVE, VISION_PAUSED, VISION_ERROR
} VisionMonitorState;
typedef struct {
    VisionMonitorState state;
    int enabled, flame_available, fall_available;
    int flame_confirmed, fall_confirmed;
    int error;
} VisionMonitorSnapshot;
enum { VISION_ALARM_FIRE = 1u, VISION_ALARM_FALL = 2u };
