#ifndef APP_RECOGNITION_H
#define APP_RECOGNITION_H
#include <stddef.h>
#include <stdint.h>

#define APP_RECOGNITION_MAX_TASKS 8u
#define APP_RECOGNITION_MAX_RESULTS 8u
#define APP_RECOGNITION_MAX_LABELS 16u
#define APP_RECOGNITION_HTTP_JSON_MAX (256u * 1024u)
#define APP_RECOGNITION_MQTT_JSON_MAX 16384u

typedef enum {
    APP_RECOGNITION_OFF=0, APP_RECOGNITION_WARMUP,
    APP_RECOGNITION_LISTENING, APP_RECOGNITION_CAPTURING,
    APP_RECOGNITION_TAIL, APP_RECOGNITION_SUSPENDED,
    APP_RECOGNITION_BACKPRESSURE, APP_RECOGNITION_ERROR,
    APP_RECOGNITION_COOLDOWN
} AppRecognitionState;
typedef enum {
    APP_RECOGNITION_UNSENT=0, APP_RECOGNITION_UPLOADING,
    APP_RECOGNITION_SUBMISSION_UNKNOWN, APP_RECOGNITION_ACCEPTED,
    APP_RECOGNITION_REJECTED /* Definitive HTTP rejection; not still uploading. */
} AppRecognitionSubmission;
typedef struct {
    char item_id[65], scheme_id[65], scheme_name[128];
    unsigned order;
    uint64_t scheme_version;
    char output_mode[24], status[24], speech_status[24];
    int has_result, has_alarm, alarm, speech_ready;
    unsigned label_count;
    char labels[APP_RECOGNITION_MAX_LABELS][128];
    char summary[2048], uncertainty[2048], details[4096];
    char error[512], speech_error[512];
} AppRecognitionResult;
typedef struct {
    char request_id[65], event_id[65], status[24];
    unsigned segment_index;
    uint64_t status_revision, config_revision, sample_start, sample_end;
    AppRecognitionSubmission submission;
    int terminal, submission_abandoned;
    uint64_t upload_bytes, upload_total, created_mono_ms, updated_mono_ms;
    long http_status;
    char error[512];
    unsigned result_count;
    AppRecognitionResult results[APP_RECOGNITION_MAX_RESULTS];
} AppRecognitionTask;
typedef struct {
    char request_id[65], event_id[65], status[24];
    unsigned segment_index;
    uint64_t status_revision;
    AppRecognitionSubmission submission;
    int terminal;
} AppRecognitionTaskSummary;
typedef struct {
    uint64_t revision, binding_epoch;
    AppRecognitionState state;
    int requested_enabled, enabled, runtime_active, configured, bound;
    int config_valid, effective_enabled, text_capable;
    int aed_ready, automatic_supported, bcd_available, detector_error;
    int aed_event, aed_loud;
    float rms_dbfs, aed_db;
    uint64_t config_revision;
    unsigned scheme_count, cap_samples, active_tasks, pending_segments;
    int64_t monthly_limit, used, remaining;
    unsigned preroll_ms, event_ms, tail_remaining_ms, segment_index;
    unsigned cooldown_seconds, cooldown_remaining_ms;
    int speech_enabled, speech_playing, speech_available;
    char speech_error[192];
    uint64_t capture_epoch, sample_end, gaps, dropped_samples;
    char device_hint[24], status[192], error[512], trigger[24], event_id[65];
    char schemes[1024];
    long last_http_status;
    int last_code;
    unsigned task_count;
    AppRecognitionTaskSummary tasks[APP_RECOGNITION_MAX_TASKS];
    int has_current_task;
    AppRecognitionTask current_task;
} AppRecognitionSnapshot;
typedef struct {
    const char *server;       /* HTTPS root; missing disables only recognition. */
    const char *device_id;
    const char *mqtt_token;   /* Formal device credential, never a chat token. */
    const char *ca_file;
    uint64_t binding_epoch;   /* Stable across ordinary same-binding reconnect. */
} AppRecognitionRuntimeConfig;

/* Product-control lifecycle only. No extra TiRTC instance or audio reader.
 * init starts no microphone or HTTP; local listening defaults OFF. */
int app_recognition_init(void);
void app_recognition_shutdown(void);
int app_recognition_runtime_start(const AppRecognitionRuntimeConfig *config);
/* Cancel/join outside LVGL/MQTT callbacks; ordinary reconnect preserves bounded
 * task IDs/results for the same identity, but never carries PCM or credentials.
 * unbound!=0 also invalidates binding and erases all old task/result state. */
void app_recognition_runtime_stop(int unbound);
/* High-priority nonblocking invalidation for an unbind callback. Stop/join is
 * still required at the orderly runtime boundary. Late results are rejected. */
void app_recognition_invalidate_binding(void);

/* UI/control operations are nonblocking. The requested choice survives an
 * ordinary offline/reconnect; collection still requires an authenticated,
 * enabled runtime. Stop immediately forbids new recording/POST. Unbinding
 * clears the choice; worker owns media and HTTP. */
int app_recognition_set_enabled(int enabled);
/* Applies to the next event; an active cooldown never shortens on a setting
 * change. This preference does not enable microphone capture. */
int app_recognition_set_cooldown(unsigned seconds);
/* Independent product playback preference. Enabling speech never starts
 * monitoring. These operations enqueue/cancel work without blocking LVGL. */
int app_recognition_set_speech_enabled(int enabled);
int app_recognition_replay(void);
void app_recognition_stop_speech(void);
void app_recognition_set_page_visible(int visible);
void app_recognition_refresh(void);
int app_recognition_snapshot(AppRecognitionSnapshot *out);
/* type is recognition_result or recognition_config_changed. payload is borrowed
 * cJSON only for this call; implementation copies into a bounded owned mailbox.
 * Oversized/invalid MQTT must call notify_overflow instead of parsing a prefix. */
struct cJSON;
void app_recognition_notify(const char *type,const struct cJSON *payload);
void app_recognition_notify_overflow(void);
#endif
