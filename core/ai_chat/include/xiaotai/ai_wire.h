// SPDX-License-Identifier: MIT
#pragma once
/* The AI service's conversation protocol (L2), as deployed firmware speaks it:
 * JSON-RPC 2.0 messages on the RTC connection's command channel, word
 * XIAOTAI_AI_WIRE_COMMAND (0x2100, the vendor-application range).
 *
 *   device -> agent  {"jsonrpc":"2.0","id":"<16 hex>","method":"start_session",
 *                     "params":{"device_id":..,"role_id":..,
 *                               "input_audio":{"codec":"g711a","sample_rate":8000,"channels":1},
 *                               "output_audio":{ same }}}
 *   agent -> device  the reply: {"id":"<same>","result":{"session_id":"..",
 *                     "input_audio":{..},"output_audio":{..}}} or {"id":..,"error":..}
 *                    then methods: "caption" (params caption_type 1 the AI,
 *                     otherwise the user; text; is_final; emotion),
 *                     "round_start", "round_end", "interrupt", "end_session"
 *   device -> agent  {"jsonrpc":"2.0","method":"submit_speech"} when the user is
 *                    done speaking, {"jsonrpc":"2.0","method":"end_session"} to
 *                    finish.
 *
 * Audio is G.711 A-law at 8 kHz, mono, both ways (core/media), on stream
 * XIAOTAI_AI_WIRE_STREAM. Pure functions on the caller's memory over the
 * common JSON library: no allocation, no state, no log. Migrated from the 2.x
 * AI talk module (ai_talk_protocol.c), whose rules it keeps (a reply is a
 * message without "method"; "g711a" or its alias "alaw"). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_AI_WIRE_COMMAND 0x2100U
#define XIAOTAI_AI_WIRE_STREAM 1U
#define XIAOTAI_AI_WIRE_REQUEST_ID_MAX 17U  /* 16 hexadecimal digits and the terminator */
#define XIAOTAI_AI_WIRE_REQUEST_MAX 768U    /* the start_session text */
#define XIAOTAI_AI_WIRE_RESPONSE_MAX 512U   /* a device_action JSON-RPC reply */
#define XIAOTAI_AI_WIRE_TEXT_MAX 1024U      /* a caption's text, with the terminator; longer: truncated, "" */
#define XIAOTAI_AI_WIRE_EMOTION_MAX 32U
#define XIAOTAI_AI_WIRE_ID_MAX 65U          /* JSON-RPC string id, with terminator */
#define XIAOTAI_AI_WIRE_NAME_MAX 65U        /* contact name or target id, with terminator */
#define XIAOTAI_AI_WIRE_ROOM_CODE_MAX 7U    /* 6 ASCII digits and the terminator */
#define XIAOTAI_AI_WIRE_ROOM_PASS_MAX 5U    /* 4 ASCII digits and the terminator */
#define XIAOTAI_AI_WIRE_TOKENS 96U          /* JSON values of one message */
#define XIAOTAI_AI_WIRE_END_SESSION "{\"jsonrpc\":\"2.0\",\"method\":\"end_session\"}"
/* The user finished speaking (a "done" button): the agent answers now. */
#define XIAOTAI_AI_WIRE_SUBMIT "{\"jsonrpc\":\"2.0\",\"method\":\"submit_speech\"}"

/* True when word is the conversation's command (either direction's form:
 * the reply bit and the shifted command form are both accepted). */
bool xiaotai_ai_wire_is_command(uint32_t word);

/* The start_session request into out. XIAOTAI_ERR_INVALID_ARG for a missing
 * value, XIAOTAI_ERR_INVALID_SIZE when it does not fit. */
xiaotai_err_t xiaotai_ai_wire_start(char *out, size_t capacity, const char *request_id, const char *device_id,
                                    const char *role, size_t *length);

typedef enum {
    XIAOTAI_AI_WIRE_INVALID = 0,   /* not one JSON object, or too many values */
    XIAOTAI_AI_WIRE_ACCEPTED,      /* the reply to request_id with a session and G.711 both ways */
    XIAOTAI_AI_WIRE_REFUSED,       /* the reply to request_id with an error */
    XIAOTAI_AI_WIRE_UNSUPPORTED,   /* the reply to request_id without a session or with other audio */
    XIAOTAI_AI_WIRE_OTHER_REPLY,   /* a reply to something else */
    XIAOTAI_AI_WIRE_CAPTION,
    XIAOTAI_AI_WIRE_ROUND_START,
    XIAOTAI_AI_WIRE_ROUND_END,
    XIAOTAI_AI_WIRE_INTERRUPT,
    XIAOTAI_AI_WIRE_END,
    XIAOTAI_AI_WIRE_METHOD,        /* device_action / tools/call / call_intent / other method */
} xiaotai_ai_wire_kind_t;

typedef enum {
    XIAOTAI_AI_WIRE_TOOL_UNKNOWN = 0,  /* unrecognized method or action */
    XIAOTAI_AI_WIRE_TOOL_CALL_CONTACT, /* call WeChat or device contact */
    XIAOTAI_AI_WIRE_TOOL_JOIN_ROOM,    /* join room by 6-digit code (+ optional 4-digit password) */
    XIAOTAI_AI_WIRE_TOOL_FORBIDDEN,    /* forbidden voice action (hangup / leave_room / create_room / etc.) */
    XIAOTAI_AI_WIRE_TOOL_INVALID,      /* allowed tool with missing, malformed or out-of-range parameters */
} xiaotai_ai_wire_tool_kind_t;

typedef enum {
    XIAOTAI_AI_WIRE_CHANNEL_AUTO = 0,
    XIAOTAI_AI_WIRE_CHANNEL_DEVICE,
    XIAOTAI_AI_WIRE_CHANNEL_WECHAT,
} xiaotai_ai_wire_channel_t;

typedef enum {
    XIAOTAI_AI_WIRE_MEDIA_DEFAULT = 0, /* unspecified: WeChat defaults to video if capable, device audio */
    XIAOTAI_AI_WIRE_MEDIA_AUDIO,
    XIAOTAI_AI_WIRE_MEDIA_VIDEO,
} xiaotai_ai_wire_media_t;

typedef enum {
    XIAOTAI_AI_WIRE_ID_NONE = 0,
    XIAOTAI_AI_WIRE_ID_STRING,
    XIAOTAI_AI_WIRE_ID_INT,
} xiaotai_ai_wire_id_kind_t;

typedef struct {
    xiaotai_ai_wire_kind_t kind;
    /* CAPTION */
    bool from_ai;       /* caption_type 1 */
    bool final;         /* is_final */
    bool pieces;        /* mode 1: a piece of a sentence to append */
    char text[XIAOTAI_AI_WIRE_TEXT_MAX];      /* UTF-8 */
    bool truncated;     /* the text did not fit: text is "" */
    char emotion[XIAOTAI_AI_WIRE_EMOTION_MAX]; /* "" when none */
    /* METHOD (tool call) */
    xiaotai_ai_wire_tool_kind_t tool_kind;
    bool reply_required; /* true for JSON-RPC requests carrying a valid id */
    xiaotai_ai_wire_id_kind_t id_kind;
    int64_t id_int;
    char id_str[XIAOTAI_AI_WIRE_ID_MAX];
    xiaotai_ai_wire_channel_t channel;
    xiaotai_ai_wire_media_t media;
    char target_name[XIAOTAI_AI_WIRE_NAME_MAX];
    char target_id[XIAOTAI_AI_WIRE_NAME_MAX];
    char room_code[XIAOTAI_AI_WIRE_ROOM_CODE_MAX];
    char room_password[XIAOTAI_AI_WIRE_ROOM_PASS_MAX];
} xiaotai_ai_wire_message_t;

/* Reads one message of size bytes (not terminated; blanks around it are
 * ignored). request_id: the pending start_session's id, NULL or "" after the
 * handshake. *out is always written. */
void xiaotai_ai_wire_read(const char *text, size_t size, const char *request_id, xiaotai_ai_wire_message_t *out);

/* Encodes a JSON-RPC 2.0 tool-call reply for msg into out.
 * When ok is true, writes result {ok:true, status, message, optional
 * contact_type/target_device_id/matched_name}. When ok is false, writes
 * error {code, message, data:{status, ok:false}}.
 * Returns XIAOTAI_ERR_INVALID_ARG if out/msg is NULL or msg has no valid id,
 * XIAOTAI_ERR_INVALID_SIZE if the encoded JSON does not fit capacity. */
xiaotai_err_t xiaotai_ai_wire_tool_reply(char *out, size_t capacity, const xiaotai_ai_wire_message_t *msg,
                                         bool ok, int32_t error_code, const char *status, const char *message,
                                         const char *contact_type, const char *target_id,
                                         const char *matched_name, size_t *length);

#ifdef __cplusplus
}
#endif
