// SPDX-License-Identifier: MIT
#pragma once
/* [any] Synchronous AI conversation codecs. Inputs borrowed until return.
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

typedef enum {
    XIAOTAI_CLOUD_AI_INVALID = 0,   /* not one JSON object, or too many values */
    XIAOTAI_CLOUD_AI_ACCEPTED,      /* the reply to request_id with a session and G.711 both ways */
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
    XIAOTAI_CLOUD_AI_TOOL_UNKNOWN = 0,  /* unrecognized method or action */
    XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT, /* call WeChat or device contact */
    XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM,    /* join room by 6-digit code (+ optional 4-digit password) */
    XIAOTAI_CLOUD_AI_TOOL_FORBIDDEN,    /* forbidden voice action (hangup / leave_room / create_room / etc.) */
    XIAOTAI_CLOUD_AI_TOOL_INVALID,      /* allowed tool with missing, malformed or out-of-range parameters */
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

typedef struct xiaotai_cloud_ai_message {
    xiaotai_cloud_ai_kind kind;
    /* CAPTION */
    bool from_ai;       /* caption_type 1 */
    bool final;         /* is_final */
    bool pieces;        /* mode 1: a piece of a sentence to append */
    char text[XIAOTAI_CLOUD_AI_TEXT_MAX];      /* UTF-8 */
    bool truncated;     /* the text did not fit: text is "" */
    char emotion[XIAOTAI_CLOUD_AI_EMOTION_MAX]; /* "" when none */
    /* METHOD (tool call) */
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
} xiaotai_cloud_ai_message;

/* Only the first size bytes are sent using word. */
typedef struct xiaotai_cloud_ai_packet {
    uint32_t word;
    size_t size;
    uint8_t payload[XIAOTAI_CLOUD_AI_REQUEST_MAX];
} xiaotai_cloud_ai_packet;

/* [any] Recognizes both directions, including shifted and reply forms. */
bool xiaotai_cloud_ai_is_command(uint32_t word);

/* [any] Read exactly size bytes. request_id is the pending handshake id
 * or NULL/empty after acceptance. Clear non-NULL outputs on entry. Missing
 * input, malformed data or missing message output yields INVALID and no
 * packet. Optional interrupt receives a ready-to-send packet only when an
 * accepted session supplies a usable id that fits. Otherwise size stays zero. */
void xiaotai_cloud_ai_read(const char *text, size_t size, const char *request_id,
                           xiaotai_cloud_ai_message *out, xiaotai_cloud_ai_packet *interrupt);

/* [any] Encoders return OK with a complete packet. INVALID_ARG for missing
 * required values, invalid reply id or channel. INVALID_SIZE for overflow.
 * On error clear the supplied packet. Start requires all three strings. */
xiaotai_err_t xiaotai_cloud_ai_start(const char *request_id, const char *device_id, const char *role,
                                     xiaotai_cloud_ai_packet *out);
xiaotai_err_t xiaotai_cloud_ai_submit(xiaotai_cloud_ai_packet *out);
xiaotai_err_t xiaotai_cloud_ai_end(xiaotai_cloud_ai_packet *out);

/* [any] Reply only to a request with reply_required. status and message are
 * required. On success AUTO omits the channel, target_id and matched_name
 * are optional. On failure use error_code and ignore contact details. */
xiaotai_err_t xiaotai_cloud_ai_tool_reply(const xiaotai_cloud_ai_message *request, bool ok,
                                          int32_t error_code, const char *status, const char *message,
                                          xiaotai_cloud_ai_channel channel, const char *target_id,
                                          const char *matched_name, xiaotai_cloud_ai_packet *out);

#ifdef __cplusplus
}
#endif
