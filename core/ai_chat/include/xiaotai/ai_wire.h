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
#define XIAOTAI_AI_WIRE_TEXT_MAX 1024U      /* a caption's text, with the terminator; longer: truncated, "" */
#define XIAOTAI_AI_WIRE_EMOTION_MAX 32U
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
    XIAOTAI_AI_WIRE_METHOD,        /* another method (a tool call): not handled here */
} xiaotai_ai_wire_kind_t;

typedef struct {
    xiaotai_ai_wire_kind_t kind;
    /* CAPTION */
    bool from_ai;       /* caption_type 1 */
    bool final;         /* is_final */
    bool pieces;        /* mode 1: a piece of a sentence to append */
    char text[XIAOTAI_AI_WIRE_TEXT_MAX];      /* UTF-8 */
    bool truncated;     /* the text did not fit: text is "" */
    char emotion[XIAOTAI_AI_WIRE_EMOTION_MAX]; /* "" when none */
} xiaotai_ai_wire_message_t;

/* Reads one message of size bytes (not terminated; blanks around it are
 * ignored). request_id: the pending start_session's id, NULL or "" after the
 * handshake. *out is always written. */
void xiaotai_ai_wire_read(const char *text, size_t size, const char *request_id, xiaotai_ai_wire_message_t *out);

#ifdef __cplusplus
}
#endif
