// SPDX-License-Identifier: MIT
#pragma once
/* [any] Stateless call, caption and profile codecs. Borrow inputs only
 * during the call. Use separate output storage for concurrent invocations.
 * A zero frame has kind NONE and cannot be sent. Session zero denotes
 * the current call. Read only the union member selected by kind. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX 1024U   /* bytes of one frame's text */
#define XIAOTAI_CLOUD_PROTOCOL_PEER_MAX 48U      /* with the terminator */
#define XIAOTAI_CLOUD_PROTOCOL_REASON_MAX 32U    /* with the terminator */
#define XIAOTAI_CLOUD_PROTOCOL_TEXT_MAX 256U     /* a caption, UTF-8, with the terminator */
#define XIAOTAI_CLOUD_PROTOCOL_FIELD_MAX 48U     /* a profile string, with the terminator */
#define XIAOTAI_CLOUD_PROTOCOL_VERSION_MAX 24U   /* "major.minor.patch[-rc.N|-dev]", with the terminator */

typedef enum {
    XIAOTAI_CLOUD_PROTOCOL_NONE = 0,
    XIAOTAI_CLOUD_PROTOCOL_CALL_INCOMING,
    XIAOTAI_CLOUD_PROTOCOL_CALL_ACCEPT,
    XIAOTAI_CLOUD_PROTOCOL_CALL_REJECT,
    XIAOTAI_CLOUD_PROTOCOL_CALL_HANGUP,
    XIAOTAI_CLOUD_PROTOCOL_AI_CAPTION,
    XIAOTAI_CLOUD_PROTOCOL_DEVICE_PROFILE,
} xiaotai_cloud_protocol_kind;

/* The AI service's ten emotion words, in its order. */
typedef enum {
    XIAOTAI_CLOUD_PROTOCOL_EMOTION_NONE = 0, /* the caption brought none */
    XIAOTAI_CLOUD_PROTOCOL_EMOTION_NEUTRAL,  /* 中性 */
    XIAOTAI_CLOUD_PROTOCOL_EMOTION_HAPPY,    /* 开心 */
    XIAOTAI_CLOUD_PROTOCOL_EMOTION_EXCITED,  /* 兴奋 */
    XIAOTAI_CLOUD_PROTOCOL_EMOTION_GENTLE,   /* 温和 */
    XIAOTAI_CLOUD_PROTOCOL_EMOTION_COMFORT,  /* 安慰 */
    XIAOTAI_CLOUD_PROTOCOL_EMOTION_THINKING, /* 思考 */
    XIAOTAI_CLOUD_PROTOCOL_EMOTION_SURPRISED,/* 惊讶 */
    XIAOTAI_CLOUD_PROTOCOL_EMOTION_SERIOUS,  /* 严肃 */
    XIAOTAI_CLOUD_PROTOCOL_EMOTION_SLEEPY,   /* 困倦 */
    XIAOTAI_CLOUD_PROTOCOL_EMOTION_CONFUSED, /* 困惑 */
} xiaotai_cloud_protocol_emotion;
#define XIAOTAI_CLOUD_PROTOCOL_EMOTIONS 10U

typedef struct xiaotai_cloud_protocol_call {
    uint32_t session;
    char peer[XIAOTAI_CLOUD_PROTOCOL_PEER_MAX];     /* call.incoming only (required, not empty) */
    char reason[XIAOTAI_CLOUD_PROTOCOL_REASON_MAX]; /* call.reject only; "" when absent */
} xiaotai_cloud_protocol_call;

typedef struct xiaotai_cloud_protocol_caption {
    bool ai;      /* caption_type 1 (the AI); false: the user's words */
    bool final;   /* is_final: the sentence is complete */
    xiaotai_cloud_protocol_emotion emotion;
    char text[XIAOTAI_CLOUD_PROTOCOL_TEXT_MAX];
} xiaotai_cloud_protocol_caption;

typedef struct xiaotai_cloud_protocol_profile {
    char chip_model[XIAOTAI_CLOUD_PROTOCOL_FIELD_MAX];       /* required */
    char board_model[XIAOTAI_CLOUD_PROTOCOL_FIELD_MAX];      /* required */
    char hw_rev[XIAOTAI_CLOUD_PROTOCOL_FIELD_MAX];           /* "" when absent */
    char firmware_family[XIAOTAI_CLOUD_PROTOCOL_FIELD_MAX];  /* "" when absent */
    char firmware_version[XIAOTAI_CLOUD_PROTOCOL_VERSION_MAX]; /* required, "major.minor.patch" */
    uint32_t build_number;  /* see xiaotai_cloud_protocol_version; written when has_build */
    bool has_build;
} xiaotai_cloud_protocol_profile;

typedef struct xiaotai_cloud_protocol_frame {
    xiaotai_cloud_protocol_kind kind;
    union {
        xiaotai_cloud_protocol_call call;
        xiaotai_cloud_protocol_caption caption;
        xiaotai_cloud_protocol_profile profile;
    } u;
} xiaotai_cloud_protocol_frame;

/* [any] Parses one frame of length bytes (not necessarily terminated).
 * XIAOTAI_ERR_INVALID_SIZE: longer than XIAOTAI_CLOUD_PROTOCOL_FRAME_MAX, more than
 *   48 values, or a string longer than its field;
 * XIAOTAI_ERR_NOT_SUPPORTED: a "type" this layer does not know;
 * XIAOTAI_ERR_INVALID_ARG: anything else that is not a valid frame.
 * *frame is cleared first and filled only on XIAOTAI_OK. */
xiaotai_err_t xiaotai_cloud_protocol_parse(const char *text, size_t length, xiaotai_cloud_protocol_frame *frame);

/* [any] Writes the frame as JSON into out (terminated); *length (may be NULL)
 * receives its length. XIAOTAI_ERR_INVALID_ARG for a frame parse would
 * refuse (an unknown kind, an empty peer, an unterminated field, a caption
 * longer than its field); XIAOTAI_ERR_INVALID_SIZE when out is too small
 * (out is "" then). What it writes parses back to the same frame. */
xiaotai_err_t xiaotai_cloud_protocol_write(const xiaotai_cloud_protocol_frame *frame, char *out, size_t capacity,
                                     size_t *length);

/* [any] "call.incoming", ...; NULL for an unknown kind. */
const char *xiaotai_cloud_protocol_kind_name(xiaotai_cloud_protocol_kind kind);
/* [any] The English name ("neutral", "happy", ...) and the service's word
 * ("中性", "开心", ...); NULL for NONE or out of range. */
const char *xiaotai_cloud_protocol_emotion_name(xiaotai_cloud_protocol_emotion emotion);
const char *xiaotai_cloud_protocol_emotion_word(xiaotai_cloud_protocol_emotion emotion);
/* [any] The emotion for a word or an English name (exact, case-sensitive);
 * NONE for anything else, including NULL and "". */
xiaotai_cloud_protocol_emotion xiaotai_cloud_protocol_emotion_find(const char *text);

/* [any] The build number of a firmware version, as the device profile sends
 * it: "1.2.3" XIAOTAI_CLOUD_PROTOCOL_BUILD_RELEASE, "1.2.3-rc.N" N (1..999),
 * "1.2.3-dev" XIAOTAI_CLOUD_PROTOCOL_BUILD_DEV, so that versions order. core
 * (capacity >= XIAOTAI_CLOUD_PROTOCOL_VERSION_MAX) receives "1.2.3".
 * XIAOTAI_ERR_INVALID_ARG for any other text (core "" then). */
#define XIAOTAI_CLOUD_PROTOCOL_BUILD_DEV 0U
#define XIAOTAI_CLOUD_PROTOCOL_BUILD_RELEASE 1000U
xiaotai_err_t xiaotai_cloud_protocol_version(const char *version, char *core, size_t capacity, uint32_t *build);

/* [any] Fills a device profile frame from the firmware's own facts: version
 * is the build's version text ("3.0.0-dev", "3.0.0-rc.2", "3.0.0"). Send the
 * numeric version with its corresponding build number.
 * hw_rev and family may be NULL or "" (left out of the frame).
 * XIAOTAI_ERR_INVALID_ARG, with *frame cleared, for a NULL frame, a version
 * that is not one of those forms, an empty chip or board, or a text longer
 * than its field: no placeholder is ever sent in place of a real value. */
xiaotai_err_t xiaotai_cloud_protocol_profile_fill(xiaotai_cloud_protocol_frame *frame, const char *version, const char *chip,
                                            const char *board, const char *hw_rev, const char *family);

#ifdef __cplusplus
}
#endif
