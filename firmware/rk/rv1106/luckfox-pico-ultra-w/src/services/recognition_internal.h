#ifndef RECOGNITION_INTERNAL_H
#define RECOGNITION_INTERNAL_H
#include "app_recognition.h"
#include "rv1106_media.h"
#include <cjson/cJSON.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#define REC_RATE 16000u
#define REC_PREROLL_SAMPLES (5u * REC_RATE)
/* Product policy: confirm a sustained sound, retain five seconds before its
 * confirmation, record at least ten seconds afterward, then finish after a
 * quiet tail or at a total of twenty seconds. */
#define REC_POSTROLL_SAMPLES (10u * REC_RATE)
#define REC_EVENT_MAX_SAMPLES (20u * REC_RATE)
#define REC_SOUND_CONFIRM_SAMPLES (REC_RATE / 5u)
#define REC_QUIET_TAIL_SAMPLES (REC_RATE * 3u / 5u)
#define REC_SOUND_MIN_DBFS (-45.0f)
#define REC_DEFAULT_COOLDOWN_SECONDS 60u
#define REC_CAP_MAX (60u * REC_RATE)
#define REC_BUFFER_COUNT 2u
#define REC_UNKNOWN_WATCHDOG_NS UINT64_C(30000000000)
#define REC_CONNECT_TIMEOUT_MS 3000L
#define REC_HTTP_TIMEOUT_MS 20000L

typedef struct {
    int valid, effective_enabled, text_capable;
    uint64_t revision;
    unsigned cap_samples, scheme_count;
    int64_t monthly_limit, used;
    char reason[192];
    struct { char id[65], name[128], output_mode[24]; uint64_t version; } schemes[8];
} RecConfig;
typedef enum { REC_FREE=0, REC_FILLING, REC_SEALED, REC_SENDING, REC_RETRY_HELD, REC_ERASING } RecBufferState;
typedef struct {
    int16_t *pcm;
    RecBufferState state;
    size_t samples;
    uint64_t sample_start, sample_end, config_revision, capture_epoch;
    unsigned work_epoch;
    unsigned segment_index;
    char event_id[65], request_id[65];
} RecSegment;
typedef struct {
    int16_t *ring, *preroll;
    RecSegment buffers[REC_BUFFER_COUNT];
    unsigned ring_count, ring_head, cap_samples;
    unsigned work_epoch;
    uint64_t ring_start, ring_end, capture_epoch, revision;
    uint64_t frame_ns, expected_next, last_frame_ns;
    uint64_t event_start, event_end, event_next, event_limit;
    uint64_t preroll_start, preroll_end, next_event, dropped_samples, gaps;
    uint64_t cooldown_until_ns;
    unsigned cooldown_seconds;
    unsigned next_segment, sound_samples;
    int current, event_active, event_finishing, have_sequence, enabled;
    AppRecognitionState state;
    char prefix[17], event_id[65], trigger[24], reason[192];
    Rv1106PcmFrame last;
} RecCapture;

uint64_t rec_millis(void);
void rec_erase(void *data,size_t bytes);
int rec_id_valid(const char *text);
int rec_utf8_valid(const char *text,size_t *characters);
/* Independent limits: never raises the generic MQTT protocol parser cap. */
cJSON *rec_json_parse(const char *data,size_t bytes,size_t maximum);
int rec_parse_config(const cJSON *root,RecConfig *out,char *error,size_t cap);
int rec_parse_task(const cJSON *root,const char *device_id,
                   AppRecognitionTask *out,char *error,size_t cap);

typedef struct {
    char server[512], device_id[65], token[2048], ca_file[512];
    uint64_t binding_epoch;
} RecCredentials;
typedef struct {
    long http_status;
    int curl_code, business_code, response_overflow, cancelled, request_started;
    size_t uploaded;
    cJSON *json;
    char error[512];
} RecHttpResult;
typedef struct {
    atomic_uint *cancel_epoch;
    unsigned expected_epoch;
    atomic_uint *binding_epoch;
    unsigned expected_binding;
    atomic_bool *stop;
    atomic_bool *submission_enabled; /* POST only; GET may run while OFF. */
    void (*progress)(void *context,size_t uploaded,size_t total);
    void *progress_context;
} RecHttpControl;
int rec_http_get(const RecCredentials *credentials,const char *path,
                 const RecHttpControl *control,RecHttpResult *out);
int rec_http_post(const RecCredentials *credentials,const RecSegment *segment,
                  const RecHttpControl *control,RecHttpResult *out);
void rec_http_result_clear(RecHttpResult *result);

/* Caller serializes these bounded in-memory operations. No hardware/network. */
int rec_capture_init(RecCapture *capture,const char *prefix);
void rec_capture_destroy(RecCapture *capture);
void rec_capture_configure(RecCapture *capture,unsigned cap_samples,uint64_t revision);
void rec_capture_enable(RecCapture *capture,int enabled,const char *reason);
int rec_capture_set_cooldown(RecCapture *capture,unsigned seconds);
void rec_capture_abort(RecCapture *capture,AppRecognitionState state,const char *reason,int clear_ring);
void rec_capture_feed(RecCapture *capture,const Rv1106PcmFrame *frame,int admit);
void rec_capture_pump(RecCapture *capture);
RecSegment *rec_capture_take(RecCapture *capture);
void rec_capture_release(RecCapture *capture,RecSegment *segment);
void rec_capture_snapshot(const RecCapture *capture,AppRecognitionSnapshot *out);
#endif
