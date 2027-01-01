// SPDX-License-Identifier: MIT
#pragma once
/* [any] Synchronous AI conversation codecs. Inputs borrowed until return
 * except for the optional METHOD view into the caller's text.
 * Concurrent calls require disjoint writable storage. Zero messages are
 * INVALID, zero packets carry no command. String capacities include NUL. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CLOUD_AI_REQUEST_ID_MAX 17U  /* 16 hexadecimal digits and the terminator */
#define XIAOTAI_CLOUD_AI_REQUEST_MAX 768U    /* the start_session text */
#define XIAOTAI_CLOUD_AI_RESPONSE_MAX 512U   /* a device_action JSON-RPC reply */
#define XIAOTAI_CLOUD_AI_TEXT_MAX 1024U      /* a caption's text, with the terminator; longer: truncated, "" */
#define XIAOTAI_CLOUD_AI_EMOTION_MAX 32U
#define XIAOTAI_CLOUD_AI_ID_MAX 65U          /* JSON-RPC string id, with terminator */
#define XIAOTAI_CLOUD_AI_NAME_MAX 65U        /* contact name or target id, with terminator */
#define XIAOTAI_CLOUD_AI_ROOM_CODE_MAX 7U    /* 6 ASCII digits and the terminator */
#define XIAOTAI_CLOUD_AI_ROOM_PASS_MAX 5U    /* 4 ASCII digits and the terminator */
#define XIAOTAI_CLOUD_AI_ACTION_MAX 96U      /* decoded tool name including NUL */
#define XIAOTAI_CLOUD_AI_ACTION_COUNT_MAX 7U /* four envelope and three payload selectors */

/* Mono in both directions. Select per handshake, independently of the
 * library build. The zero value preserves the default audio mode. */
typedef enum xiaotai_cloud_ai_audio {
    XIAOTAI_CLOUD_AI_G711A_8KHZ = 0,
    XIAOTAI_CLOUD_AI_OPUS_16KHZ
} xiaotai_cloud_ai_audio_t;

/* Mono start_session wire formats only. Keep the legacy symmetric enum
 * closed so existing callers and exhaustive switches need no changes.
 * These values do not encode transport capabilities or packet lengths. */
typedef enum {
    XIAOTAI_CLOUD_AI_FORMAT_ALAW_8KHZ = 0,
    XIAOTAI_CLOUD_AI_FORMAT_OPUS_16KHZ = 1,
    XIAOTAI_CLOUD_AI_FORMAT_ALAW_16KHZ = 2
} xiaotai_cloud_ai_audio_format_t;

/* Device directions. Valid pairs are A-law 8/8 (zero), Opus 16/16 and
 * A-law 16 up with Opus 16 down (kHz). Zero explicitly selects PCMA,
 * never automatic fallback. Select one locally supported pair per session. */
typedef struct xiaotai_cloud_ai_audio_pair {
    xiaotai_cloud_ai_audio_format_t uplink;   /* input_audio */
    xiaotai_cloud_ai_audio_format_t downlink; /* output_audio */
} xiaotai_cloud_ai_audio_pair_t;

typedef enum {
    XIAOTAI_CLOUD_AI_INVALID = 0,   /* not one JSON object, or too many values */
    XIAOTAI_CLOUD_AI_ACCEPTED,      /* the reply to request_id with a session and matching audio both ways */
    XIAOTAI_CLOUD_AI_REFUSED,       /* the reply to request_id with an error */
    XIAOTAI_CLOUD_AI_UNSUPPORTED,   /* the reply to request_id without a session or with other audio */
    XIAOTAI_CLOUD_AI_OTHER_REPLY,   /* a reply to something else */
    XIAOTAI_CLOUD_AI_CAPTION,
    XIAOTAI_CLOUD_AI_ROUND_START,
    XIAOTAI_CLOUD_AI_ROUND_END,
    XIAOTAI_CLOUD_AI_INTERRUPT,
    XIAOTAI_CLOUD_AI_END,
    XIAOTAI_CLOUD_AI_METHOD,        /* device_action / tools/call / call_intent / other method */
} xiaotai_cloud_ai_kind;

typedef enum {
    XIAOTAI_CLOUD_AI_TOOL_UNKNOWN = 0,  /* no usable tool name */
    XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT, /* call WeChat or device contact */
    XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM,    /* join room by 6-digit code (+ optional 4-digit password) */
    XIAOTAI_CLOUD_AI_TOOL_FORBIDDEN,    /* compatibility with earlier decoders only */
    XIAOTAI_CLOUD_AI_TOOL_INVALID,      /* malformed id or invalid tool parameters */
    XIAOTAI_CLOUD_AI_TOOL_ACTION,       /* generic action, including product-defined tools */
} xiaotai_cloud_ai_tool_kind;

typedef enum {
    XIAOTAI_CLOUD_AI_CHANNEL_AUTO = 0,
    XIAOTAI_CLOUD_AI_CHANNEL_DEVICE,
    XIAOTAI_CLOUD_AI_CHANNEL_WECHAT,
} xiaotai_cloud_ai_channel;

typedef enum {
    XIAOTAI_CLOUD_AI_MEDIA_DEFAULT = 0, /* unspecified */
    XIAOTAI_CLOUD_AI_MEDIA_AUDIO,
    XIAOTAI_CLOUD_AI_MEDIA_VIDEO,
} xiaotai_cloud_ai_media;

typedef enum {
    XIAOTAI_CLOUD_AI_ID_NONE = 0,
    XIAOTAI_CLOUD_AI_ID_STRING,
    XIAOTAI_CLOUD_AI_ID_INT,
} xiaotai_cloud_ai_id_kind;

typedef struct xiaotai_cloud_ai_caption {
    bool from_ai;       /* caption_type 1 */
    bool final;         /* is_final */
    bool pieces;        /* mode 1: a piece of a sentence to append */
    char text[XIAOTAI_CLOUD_AI_TEXT_MAX];      /* UTF-8 */
    bool truncated;     /* the text did not fit: text is "" */
    char emotion[XIAOTAI_CLOUD_AI_EMOTION_MAX]; /* "" when none */
} xiaotai_cloud_ai_caption;

typedef struct xiaotai_cloud_ai_method {
    xiaotai_cloud_ai_tool_kind tool_kind;
    bool reply_required; /* true for requests carrying a valid id */
    xiaotai_cloud_ai_id_kind id_kind;
    int64_t id_int;
    char id_str[XIAOTAI_CLOUD_AI_ID_MAX];
    xiaotai_cloud_ai_channel channel;
    xiaotai_cloud_ai_media media;
    char target_name[XIAOTAI_CLOUD_AI_NAME_MAX];
    char target_id[XIAOTAI_CLOUD_AI_NAME_MAX];
    char room_code[XIAOTAI_CLOUD_AI_ROOM_CODE_MAX];
    char room_password[XIAOTAI_CLOUD_AI_ROOM_PASS_MAX];
    /* The codec decodes names and parameters. Product policy in layer 2
     * decides whether to allow them. actions[0] is the selected name for
     * a valid tool. Check all action_count names before dispatch, including
     * alternate selectors in an envelope or its nested payload. Names keep
     * their case and omit surrounding ASCII whitespace. Never truncate. */
    size_t action_count;
    char actions[XIAOTAI_CLOUD_AI_ACTION_COUNT_MAX][XIAOTAI_CLOUD_AI_ACTION_MAX];
    /* Exact params value, including wrappers, or NULL/0 when absent.
     * Not NUL-terminated. Valid only while the original read input is
     * alive and unchanged. Copy before deferring work. May contain secrets. */
    const char *raw_params_json;
    size_t raw_params_size;
} xiaotai_cloud_ai_method;

typedef union xiaotai_cloud_ai_payload {
    xiaotai_cloud_ai_caption caption;
    xiaotai_cloud_ai_method method;
} xiaotai_cloud_ai_payload;

/* Only CAPTION and METHOD have a payload. Read the matching member only. */
typedef struct xiaotai_cloud_ai_message {
    xiaotai_cloud_ai_kind kind;
    xiaotai_cloud_ai_payload u;
} xiaotai_cloud_ai_message;

/* Opaque caller storage for decoding and interrupt construction. Keep this
 * and both outputs in owner storage off the 3072-byte handler stack. No
 * initialization required. Reuse only after return, never across concurrent
 * reads. The codec retains no pointer and uses no shared mutable scratch. */
typedef struct xiaotai_cloud_ai_scratch {
    uint64_t reserved[288];
} xiaotai_cloud_ai_scratch_t;

/* Only the first size bytes are sent using word. */
typedef struct xiaotai_cloud_ai_packet {
    uint32_t word;
    size_t size;
    uint8_t payload[XIAOTAI_CLOUD_AI_REQUEST_MAX];
} xiaotai_cloud_ai_packet;

/* [any] Recognizes both directions, including shifted and reply forms. */
bool xiaotai_cloud_ai_is_command(uint32_t word);

/* [any] Read size bytes. Pass the same audio mode used at start and the
 * pending request_id (NULL or empty after acceptance). A matching reply
 * with missing session or mismatched audio yields OK with kind UNSUPPORTED.
 * Optional interrupt receives a complete packet only on ACCEPTED with a
 * usable session id that fits. Otherwise its size is zero.
 * INVALID_ARG for NULL text, scratch or out, or an unknown audio mode.
 * INVALID_RESPONSE for malformed data, INVALID_SIZE for decoder limits.
 * Clear supplied outputs on error (INVALID message and empty packet). */
xiaotai_err_t xiaotai_cloud_ai_read(const char *text, size_t size, const char *request_id,
                                    xiaotai_cloud_ai_audio_t audio, xiaotai_cloud_ai_scratch_t *scratch,
                                    xiaotai_cloud_ai_message *out, xiaotai_cloud_ai_packet *interrupt);

/* [any] Encoders return OK with a complete packet. INVALID_ARG for missing
 * required values, invalid audio mode, reply id or channel. INVALID_SIZE
 * for overflow. On error clear the supplied packet.
 * Start requires nonempty request_id and device_id. NULL and empty role_id
 * both select the default role and encode as the empty string. */
xiaotai_err_t xiaotai_cloud_ai_start(const char *request_id, const char *device_id, const char *role_id,
                                     xiaotai_cloud_ai_audio_t audio, xiaotai_cloud_ai_packet *out);
xiaotai_err_t xiaotai_cloud_ai_submit(xiaotai_cloud_ai_packet *out);
xiaotai_err_t xiaotai_cloud_ai_end(xiaotai_cloud_ai_packet *out);

/* [any] Directional variants inherit start/read lifetimes, size limits,
 * output clearing and errors. Borrow pair until return. NULL pair, unknown
 * formats or an invalid combination return INVALID_ARG. The caller checks
 * local capabilities first and reports NOT_SUPPORTED if no pair is usable.
 *
 * start_pair writes "alaw" or "opus", sample_rate in Hz and channels=1
 * independently for each direction. NULL or empty role_id still writes "".
 * Legacy start/read retain their symmetric modes and original wire behavior. */
xiaotai_err_t xiaotai_cloud_ai_start_pair(const char *request_id, const char *device_id, const char *role_id,
                                          const xiaotai_cloud_ai_audio_pair_t *pair, xiaotai_cloud_ai_packet *out);

/* [any] Pass the exact pair selected at start. Only a matching success
 * reply with a nonempty result.session_id string and both result.input_audio
 * and result.output_audio matching codec, sample_rate and channels yields
 * ACCEPTED. Accept "alaw" and "g711a" as aliases at the selected rate.
 * Never fill missing fields from the request. No frame_duration_ms is
 * required or implied. As in read, unrelated replies yield OTHER_REPLY
 * and a matching error yields REFUSED. Otherwise a matching reply with
 * a missing session or audio field or a mismatch in either direction yields
 * OK with kind UNSUPPORTED and no interrupt packet. Non-replies follow read.
 * The owner must withhold uplink until ACCEPTED and end the session on
 * refusal, incompatibility or timeout. */
xiaotai_err_t xiaotai_cloud_ai_read_pair(const char *text, size_t size, const char *request_id,
                                         const xiaotai_cloud_ai_audio_pair_t *pair, xiaotai_cloud_ai_scratch_t *scratch,
                                         xiaotai_cloud_ai_message *out, xiaotai_cloud_ai_packet *interrupt);

/* Zero initialization means no state. A present zero or false is significant. */
typedef struct xiaotai_cloud_ai_sound {
    bool has_volume;
    uint8_t volume;
    bool has_muted;
    bool muted;
} xiaotai_cloud_ai_sound;

typedef enum {
    XIAOTAI_CLOUD_AI_SOUND_NONE = 0, /* unrelated message */
    XIAOTAI_CLOUD_AI_SOUND_VALID,
    XIAOTAI_CLOUD_AI_SOUND_MISSING,
    XIAOTAI_CLOUD_AI_SOUND_TYPE,
    XIAOTAI_CLOUD_AI_SOUND_RANGE,
    XIAOTAI_CLOUD_AI_SOUND_CONFLICT, /* ambiguous selectors, duplicates or extra arguments */
} xiaotai_cloud_ai_sound_status;

/* [any] Call while the read input is alive and unchanged. Only VALID sets
 * an output field. Other statuses clear out. NULL arguments yield TYPE.
 * A single ACTION selects set_volume/volume (absolute integer volume 0..100),
 * set_mute (required boolean muted), mute (defaults to true) or unmute
 * (false only). Accept direct params or one standard tool payload wrapper.
 * Check product policy separately. Reject invalid sound arguments with
 * -32602, preserving the original request id for the reply. */
xiaotai_cloud_ai_sound_status xiaotai_cloud_ai_sound_args(const xiaotai_cloud_ai_message *request,
                                                          xiaotai_cloud_ai_sound *out);

/* [any] Same request, status, message and packet rules as tool_reply.
 * Use zero only after successful execution, passing actual volume (0..100)
 * and/or muted. Missing state or out-of-range volume yields INVALID_ARG.
 * Any nonzero code (e.g. -32602 for parameters, -32012 for execution)
 * ignores actual and emits only error with data.ok=false, never result. */
xiaotai_err_t xiaotai_cloud_ai_sound_reply(const xiaotai_cloud_ai_message *request, int32_t error_code,
                                           const char *status, const char *message,
                                           const xiaotai_cloud_ai_sound *actual, xiaotai_cloud_ai_packet *out);

/* [any] Reply only to METHOD with u.method.reply_required. status and message are
 * required. On success AUTO omits the channel, target_id and matched_name
 * are optional. On failure use error_code and ignore contact details. */
xiaotai_err_t xiaotai_cloud_ai_tool_reply(const xiaotai_cloud_ai_message *request, bool ok,
                                          int32_t error_code, const char *status, const char *message,
                                          xiaotai_cloud_ai_channel channel, const char *target_id,
                                          const char *matched_name, xiaotai_cloud_ai_packet *out);

#ifdef __cplusplus
}
#endif
