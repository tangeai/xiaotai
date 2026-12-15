/* Application protocol guards. MIT; see ../LICENSE. */
#ifndef DEVICE_PROTOCOL_H
#define DEVICE_PROTOCOL_H
#include <stddef.h>
#include <stdint.h>
#include <cjson/cJSON.h>

#define DEVICE_PROTOCOL_MAX_JSON 16384
#define DEVICE_RESTART_TEMPORARY 75
typedef struct {
    char id_json[128]; /* JSON value, preserves integer/string request IDs */
    char target[256];
    char contact_type[16]; /* empty, wechat, device */
    char call_type[16]; /* audio or video */
    uint64_t generation;
} AiCallRequest;

#define DEVICE_AI_CAPTION_CAPACITY 512
#define DEVICE_AI_CAPTION_HISTORY 8
typedef struct {
    char utterance[100], text[DEVICE_AI_CAPTION_CAPACITY];
    uint64_t sequence;
    uint64_t last_fingerprint, segment;
    int present, final, truncated;
} DeviceAiCaptionGroup;
typedef struct {
    DeviceAiCaptionGroup group[2]; /* Official caption_type: 0 ASR, 1 TTS. */
    char retired[2][DEVICE_AI_CAPTION_HISTORY][100];
    unsigned retired_next[2];
    uint64_t next_segment;
} DeviceAiCaptionState;
/* 1 accepted, 0 unrelated/stale, -1 malformed. On acceptance type and text
 * refer to the validated source and complete current paragraph. Reset the
 * state to zero between sessions; no allocation or transcript logging. */
int device_protocol_caption(const cJSON *root, DeviceAiCaptionState *state,
                            int *caption_type, const char **text);
/* Same parser, optional fixed-label decision reason; never exposes text. */
int device_protocol_caption_diagnostic(const cJSON *root, DeviceAiCaptionState *state,
                            int *caption_type, const char **text, const char **reason);

cJSON *device_protocol_parse(const char *data, size_t length);
/* Non-negative, exactly representable JSON integer; -1 for missing/invalid. */
int64_t device_protocol_assignment_version(const cJSON *object);
int device_protocol_rpc(const cJSON *root);
int device_protocol_id(const cJSON *root, char *out, size_t capacity);
/* 0: unrelated response, 1: accepted, -1: invalid/error matching response. */
int device_protocol_start_reply(const cJSON *root, const char *request_id,
    const char *up_codec, const char *down_codec, int sample_rate,
    char *session_id, size_t capacity);
const char *device_protocol_call_request(const cJSON *root, AiCallRequest *out);
/* Fresh server-authorized list only. Output is an owned JSON copy. */
const char *device_protocol_resolve_contact(const cJSON *contacts,
    const AiCallRequest *request, cJSON **contact_out);
/* JWT expiration is a scheduling hint, not authentication verification.
 * Returns conservative refresh delay in seconds, bounded to 24 hours. */
int64_t device_protocol_refresh_delay(const char *token, int64_t now_seconds);
int64_t device_protocol_token_expiry(const char *token);
/* Temporary token deadline, with 2 seconds of margin. Opaque tokens use the
 * documented 190-second default. Never extends a server token's lifetime. */
int device_protocol_temp_wait(const char *token, int64_t now_seconds, int requested);
/* Report retry floor is 30 seconds; server Retry-After can extend it. */
int device_protocol_binding_backoff(int retry_after);
#endif
