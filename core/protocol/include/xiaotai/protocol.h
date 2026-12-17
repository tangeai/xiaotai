// SPDX-License-Identifier: MIT
/* Protocol frames (L2): the JSON texts that carry call signalling, the AI
 * service's sentence captions and the device profile, parsed into plain C
 * structs and written back. Plain C11 on the JSON library (xiaotai/json.h)
 * and the port's result codes: no vendor, RTC stack or RTOS types, no
 * allocation, no framework state. What a frame makes the device do is the
 * business layer's (core/desk applies them to core/call and core/ai_chat).
 *
 * Frames, one JSON object each, at most XIAOTAI_PROTOCOL_FRAME_MAX bytes:
 *   {"type":"call.incoming","session":7,"peer":"..."}
 *   {"type":"call.accept","session":7}
 *   {"type":"call.reject","session":7,"reason":"busy"}      reason optional
 *   {"type":"call.hangup","session":7}
 *   {"type":"ai.caption","caption_type":1,"text":"...","is_final":true,"emotion":"开心"}
 *     caption_type 1: the AI speaks, 0: the user (optional, default 1);
 *     is_final marks the last caption of a sentence; emotion optional, one of
 *     the service's ten words (or its English name, xiaotai_protocol_emotion_name).
 *   {"type":"device.profile","hardware":{"chip_model":"...","board_model":"...","hw_rev":"..."},
 *    "firmware_family":"...","firmware_version":"1.2.3","build_number":1000}
 * session: 0..4294967295, 0 is "the current call". Members other than these
 * are ignored; a frame that is not JSON, is not an object, has no or an
 * unknown "type", misses a required member, has one of the wrong type, out of
 * range or longer than its field is refused as a whole and *frame is left
 * cleared. */
#ifndef XIAOTAI_PROTOCOL_H
#define XIAOTAI_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_PROTOCOL_FRAME_MAX 1024U   /* bytes of one frame's text */
#define XIAOTAI_PROTOCOL_TOKENS 48U        /* JSON values and keys in one frame */
#define XIAOTAI_PROTOCOL_PEER_MAX 48U      /* with the terminator (XIAOTAI_CALL_PEER_MAX) */
#define XIAOTAI_PROTOCOL_REASON_MAX 32U    /* with the terminator */
#define XIAOTAI_PROTOCOL_TEXT_MAX 256U     /* a caption, UTF-8, with the terminator */
#define XIAOTAI_PROTOCOL_FIELD_MAX 48U     /* a profile string, with the terminator */
#define XIAOTAI_PROTOCOL_VERSION_MAX 24U   /* "major.minor.patch[-rc.N|-dev]", with the terminator */

typedef enum {
    XIAOTAI_PROTOCOL_NONE = 0,
    XIAOTAI_PROTOCOL_CALL_INCOMING,
    XIAOTAI_PROTOCOL_CALL_ACCEPT,
    XIAOTAI_PROTOCOL_CALL_REJECT,
    XIAOTAI_PROTOCOL_CALL_HANGUP,
    XIAOTAI_PROTOCOL_AI_CAPTION,
    XIAOTAI_PROTOCOL_DEVICE_PROFILE,
} xiaotai_protocol_kind_t;

/* The AI service's ten emotion words, in its order. */
typedef enum {
    XIAOTAI_PROTOCOL_EMOTION_NONE = 0, /* the caption brought none */
    XIAOTAI_PROTOCOL_EMOTION_NEUTRAL,  /* 中性 */
    XIAOTAI_PROTOCOL_EMOTION_HAPPY,    /* 开心 */
    XIAOTAI_PROTOCOL_EMOTION_EXCITED,  /* 兴奋 */
    XIAOTAI_PROTOCOL_EMOTION_GENTLE,   /* 温和 */
    XIAOTAI_PROTOCOL_EMOTION_COMFORT,  /* 安慰 */
    XIAOTAI_PROTOCOL_EMOTION_THINKING, /* 思考 */
    XIAOTAI_PROTOCOL_EMOTION_SURPRISED,/* 惊讶 */
    XIAOTAI_PROTOCOL_EMOTION_SERIOUS,  /* 严肃 */
    XIAOTAI_PROTOCOL_EMOTION_SLEEPY,   /* 困倦 */
    XIAOTAI_PROTOCOL_EMOTION_CONFUSED, /* 困惑 */
} xiaotai_protocol_emotion_t;
#define XIAOTAI_PROTOCOL_EMOTIONS 10U

typedef struct {
    uint32_t session;
    char peer[XIAOTAI_PROTOCOL_PEER_MAX];     /* call.incoming only (required, not empty) */
    char reason[XIAOTAI_PROTOCOL_REASON_MAX]; /* call.reject only; "" when absent */
} xiaotai_protocol_call_t;

typedef struct {
    bool ai;      /* caption_type 1 (the AI); false: the user's words */
    bool final;   /* is_final: the sentence is complete */
    xiaotai_protocol_emotion_t emotion;
    char text[XIAOTAI_PROTOCOL_TEXT_MAX];
} xiaotai_protocol_caption_t;

typedef struct {
    char chip_model[XIAOTAI_PROTOCOL_FIELD_MAX];       /* required */
    char board_model[XIAOTAI_PROTOCOL_FIELD_MAX];      /* required */
    char hw_rev[XIAOTAI_PROTOCOL_FIELD_MAX];           /* "" when absent */
    char firmware_family[XIAOTAI_PROTOCOL_FIELD_MAX];  /* "" when absent */
    char firmware_version[XIAOTAI_PROTOCOL_VERSION_MAX]; /* required, "major.minor.patch" */
    uint32_t build_number;  /* see xiaotai_protocol_version; written when has_build */
    bool has_build;
} xiaotai_protocol_profile_t;

typedef struct {
    xiaotai_protocol_kind_t kind;
    union {
        xiaotai_protocol_call_t call;
        xiaotai_protocol_caption_t caption;
        xiaotai_protocol_profile_t profile;
    } u;
} xiaotai_protocol_frame_t;

/* [any] Parses one frame of length bytes (not necessarily terminated).
 * XIAOTAI_ERR_INVALID_SIZE: longer than XIAOTAI_PROTOCOL_FRAME_MAX, more than
 *   XIAOTAI_PROTOCOL_TOKENS values, or a string longer than its field;
 * XIAOTAI_ERR_NOT_SUPPORTED: a "type" this layer does not know;
 * XIAOTAI_ERR_INVALID_ARG: anything else that is not a frame above.
 * *frame is cleared first and filled only on XIAOTAI_OK. */
xiaotai_err_t xiaotai_protocol_parse(const char *text, size_t length, xiaotai_protocol_frame_t *frame);

/* [any] Writes the frame as JSON into out (terminated); *length (may be NULL)
 * receives its length. XIAOTAI_ERR_INVALID_ARG for a frame parse would
 * refuse (an unknown kind, an empty peer, an unterminated field, a caption
 * longer than its field); XIAOTAI_ERR_INVALID_SIZE when out is too small
 * (out is "" then). What it writes parses back to the same frame. */
xiaotai_err_t xiaotai_protocol_write(const xiaotai_protocol_frame_t *frame, char *out, size_t capacity,
                                     size_t *length);

/* [any] "call.incoming", ...; NULL for an unknown kind. */
const char *xiaotai_protocol_kind_name(xiaotai_protocol_kind_t kind);
/* [any] The English name ("neutral", "happy", ...) and the service's word
 * ("中性", "开心", ...); NULL for NONE or out of range. */
const char *xiaotai_protocol_emotion_name(xiaotai_protocol_emotion_t emotion);
const char *xiaotai_protocol_emotion_word(xiaotai_protocol_emotion_t emotion);
/* [any] The emotion for a word or an English name (exact, case-sensitive);
 * NONE for anything else, including NULL and "". */
xiaotai_protocol_emotion_t xiaotai_protocol_emotion_find(const char *text);

/* [any] The build number of a firmware version, as the device profile sends
 * it: "1.2.3" XIAOTAI_PROTOCOL_BUILD_RELEASE, "1.2.3-rc.N" N (1..999),
 * "1.2.3-dev" XIAOTAI_PROTOCOL_BUILD_DEV, so that versions order. core
 * (capacity >= XIAOTAI_PROTOCOL_VERSION_MAX) receives "1.2.3".
 * XIAOTAI_ERR_INVALID_ARG for any other text (core "" then). */
#define XIAOTAI_PROTOCOL_BUILD_DEV 0U
#define XIAOTAI_PROTOCOL_BUILD_RELEASE 1000U
xiaotai_err_t xiaotai_protocol_version(const char *version, char *core, size_t capacity, uint32_t *build);

/* [any] Fills a device profile frame from the firmware's own facts: version
 * is the build's version text ("3.0.0-dev", "3.0.0-rc.2", "3.0.0"; on ESP-IDF
 * PROJECT_VER, which tools/generate_3_0_config.py takes from the repository's
 * VERSION), sent as its "major.minor.patch" with the build number the text
 * gives. hw_rev and family may be NULL or "" (left out of the frame).
 * XIAOTAI_ERR_INVALID_ARG, with *frame cleared, for a NULL frame, a version
 * that is not one of those forms, an empty chip or board, or a text longer
 * than its field: no placeholder is ever sent in place of a real value. */
xiaotai_err_t xiaotai_protocol_profile_fill(xiaotai_protocol_frame_t *frame, const char *version, const char *chip,
                                            const char *board, const char *hw_rev, const char *family);

#ifdef __cplusplus
}
#endif

#endif
