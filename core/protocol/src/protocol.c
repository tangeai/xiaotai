// SPDX-License-Identifier: MIT
/* Protocol frames (xiaotai/protocol.h): read with the JSON library's token
 * table on the stack, written with its writer; nothing allocated, nothing
 * kept between calls. */
#include "xiaotai/protocol.h"

#include <string.h>

#include "xiaotai/json.h"

static const char *const k_kinds[] = {
    [XIAOTAI_PROTOCOL_CALL_INCOMING] = "call.incoming", [XIAOTAI_PROTOCOL_CALL_ACCEPT] = "call.accept",
    [XIAOTAI_PROTOCOL_CALL_REJECT] = "call.reject",     [XIAOTAI_PROTOCOL_CALL_HANGUP] = "call.hangup",
    [XIAOTAI_PROTOCOL_AI_CAPTION] = "ai.caption",       [XIAOTAI_PROTOCOL_DEVICE_PROFILE] = "device.profile",
};
#define KINDS (sizeof k_kinds / sizeof k_kinds[0])

static const struct {
    const char *name, *word;
} k_emotions[XIAOTAI_PROTOCOL_EMOTIONS + 1U] = {
    [XIAOTAI_PROTOCOL_EMOTION_NEUTRAL] = {"neutral", "中性"},
    [XIAOTAI_PROTOCOL_EMOTION_HAPPY] = {"happy", "开心"},
    [XIAOTAI_PROTOCOL_EMOTION_EXCITED] = {"excited", "兴奋"},
    [XIAOTAI_PROTOCOL_EMOTION_GENTLE] = {"gentle", "温和"},
    [XIAOTAI_PROTOCOL_EMOTION_COMFORT] = {"comfort", "安慰"},
    [XIAOTAI_PROTOCOL_EMOTION_THINKING] = {"thinking", "思考"},
    [XIAOTAI_PROTOCOL_EMOTION_SURPRISED] = {"surprised", "惊讶"},
    [XIAOTAI_PROTOCOL_EMOTION_SERIOUS] = {"serious", "严肃"},
    [XIAOTAI_PROTOCOL_EMOTION_SLEEPY] = {"sleepy", "困倦"},
    [XIAOTAI_PROTOCOL_EMOTION_CONFUSED] = {"confused", "困惑"},
};

const char *xiaotai_protocol_kind_name(xiaotai_protocol_kind_t kind)
{
    return (size_t)kind < KINDS ? k_kinds[kind] : NULL;
}

const char *xiaotai_protocol_emotion_name(xiaotai_protocol_emotion_t emotion)
{
    return (size_t)emotion <= XIAOTAI_PROTOCOL_EMOTIONS ? k_emotions[emotion].name : NULL;
}

const char *xiaotai_protocol_emotion_word(xiaotai_protocol_emotion_t emotion)
{
    return (size_t)emotion <= XIAOTAI_PROTOCOL_EMOTIONS ? k_emotions[emotion].word : NULL;
}

xiaotai_protocol_emotion_t xiaotai_protocol_emotion_find(const char *text)
{
    if (text == NULL || text[0] == '\0') return XIAOTAI_PROTOCOL_EMOTION_NONE;
    for (size_t i = 1; i <= XIAOTAI_PROTOCOL_EMOTIONS; ++i)
        if (!strcmp(text, k_emotions[i].name) || !strcmp(text, k_emotions[i].word))
            return (xiaotai_protocol_emotion_t)i;
    return XIAOTAI_PROTOCOL_EMOTION_NONE;
}

/* ------------------------------------------------------------------ versions */

/* Decimal digits at text, 1..max of them, no leading zero but a lone "0";
 * 0 when there are none or too many. */
static size_t digits(const char *text, size_t max)
{
    size_t n = 0;
    while (text[n] >= '0' && text[n] <= '9') ++n;
    if (n == 0 || n > max || (n > 1 && text[0] == '0')) return 0;
    return n;
}

xiaotai_err_t xiaotai_protocol_version(const char *version, char *core, size_t capacity, uint32_t *build)
{
    if (core != NULL && capacity) core[0] = '\0';
    if (version == NULL || core == NULL || build == NULL || capacity < XIAOTAI_PROTOCOL_VERSION_MAX)
        return XIAOTAI_ERR_INVALID_ARG;
    size_t length = 0;
    for (int part = 0; part < 3; ++part) {
        if (part && version[length++] != '.') return XIAOTAI_ERR_INVALID_ARG;
        const size_t n = digits(version + length, 5U);
        if (!n) return XIAOTAI_ERR_INVALID_ARG;
        length += n;
    }
    const char *suffix = version + length;
    uint32_t number;
    if (*suffix == '\0') {
        number = XIAOTAI_PROTOCOL_BUILD_RELEASE;
    } else if (!strcmp(suffix, "-dev")) {
        number = XIAOTAI_PROTOCOL_BUILD_DEV;
    } else {
        const size_t n = strncmp(suffix, "-rc.", 4) ? 0 : digits(suffix + 4, 3U);
        if (!n || suffix[4 + n] != '\0' || suffix[4] == '0') return XIAOTAI_ERR_INVALID_ARG;
        number = 0;
        for (size_t i = 0; i < n; ++i) number = number * 10U + (uint32_t)(suffix[4 + i] - '0');
    }
    memcpy(core, version, length);
    core[length] = '\0';
    *build = number;
    return XIAOTAI_OK;
}

static bool utf8(const char *text);

static bool copy_field(char *out, size_t capacity, const char *text, bool required)
{
    if (text == NULL) text = "";
    const size_t n = strlen(text);
    if (n >= capacity || (required && n == 0)) return false;
    memcpy(out, text, n + 1U);
    return true;
}

xiaotai_err_t xiaotai_protocol_profile_fill(xiaotai_protocol_frame_t *frame, const char *version, const char *chip,
                                            const char *board, const char *hw_rev, const char *family)
{
    if (frame == NULL) return XIAOTAI_ERR_INVALID_ARG;
    memset(frame, 0, sizeof *frame);
    frame->kind = XIAOTAI_PROTOCOL_DEVICE_PROFILE;
    xiaotai_protocol_profile_t *p = &frame->u.profile;
    if (xiaotai_protocol_version(version, p->firmware_version, sizeof p->firmware_version, &p->build_number) !=
            XIAOTAI_OK ||
        !copy_field(p->chip_model, sizeof p->chip_model, chip, true) ||
        !copy_field(p->board_model, sizeof p->board_model, board, true) ||
        !copy_field(p->hw_rev, sizeof p->hw_rev, hw_rev, false) ||
        !copy_field(p->firmware_family, sizeof p->firmware_family, family, false) || !utf8(p->chip_model) ||
        !utf8(p->board_model) || !utf8(p->hw_rev) || !utf8(p->firmware_family)) {
        memset(frame, 0, sizeof *frame);
        return XIAOTAI_ERR_INVALID_ARG;
    }
    p->has_build = true;
    return XIAOTAI_OK;
}

/* ------------------------------------------------------------------- reading */

typedef struct {
    xiaotai_json_doc_t doc;
    int object;
} reader_t;

/* Well-formed UTF-8: no stray continuation bytes, overlong forms, surrogates
 * or code points past U+10FFFF (the JSON library passes bytes on as they are). */
static bool utf8(const char *text)
{
    const unsigned char *s = (const unsigned char *)text;
    while (*s) {
        const unsigned char c = *s++;
        size_t more;
        uint32_t point;
        if (c < 0x80U) continue;
        if (c >= 0xC2U && c <= 0xDFU) more = 1, point = c & 0x1FU;
        else if (c >= 0xE0U && c <= 0xEFU) more = 2, point = c & 0x0FU;
        else if (c >= 0xF0U && c <= 0xF4U) more = 3, point = c & 0x07U;
        else return false;
        for (size_t i = 0; i < more; ++i, ++s) {
            if ((*s & 0xC0U) != 0x80U) return false;
            point = point << 6 | (*s & 0x3FU);
        }
        if ((more == 2 && (point < 0x800U || (point >= 0xD800U && point <= 0xDFFFU))) ||
            (more == 3 && (point < 0x10000U || point > 0x10FFFFU)))
            return false;
    }
    return true;
}

/* The string member key into out: NOT_FOUND when absent, INVALID_ARG for
 * another type or malformed UTF-8, INVALID_SIZE when it does not fit. */
static xiaotai_err_t member_string(const reader_t *r, int object, const char *key, char *out, size_t capacity)
{
    const int index = xiaotai_json_get(&r->doc, object, key);
    if (index < 0) return XIAOTAI_ERR_NOT_FOUND;
    if (r->doc.tokens[index].type != XIAOTAI_JSON_STRING) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t err = xiaotai_json_string(&r->doc, index, out, capacity, NULL);
    if (err != XIAOTAI_OK) out[0] = '\0';
    return err == XIAOTAI_OK && !utf8(out) ? XIAOTAI_ERR_INVALID_ARG : err;
}

static xiaotai_err_t required_string(const reader_t *r, int object, const char *key, char *out, size_t capacity)
{
    const xiaotai_err_t err = member_string(r, object, key, out, capacity);
    if (err == XIAOTAI_ERR_NOT_FOUND) return XIAOTAI_ERR_INVALID_ARG;
    if (err == XIAOTAI_OK && out[0] == '\0') return XIAOTAI_ERR_INVALID_ARG;
    return err;
}

static xiaotai_err_t optional_string(const reader_t *r, int object, const char *key, char *out, size_t capacity)
{
    const xiaotai_err_t err = member_string(r, object, key, out, capacity);
    if (err == XIAOTAI_ERR_NOT_FOUND) {
        out[0] = '\0';
        return XIAOTAI_OK;
    }
    return err;
}

/* An integer member in [0, max]: NOT_FOUND when absent. */
static xiaotai_err_t member_uint(const reader_t *r, int object, const char *key, uint32_t max, uint32_t *value)
{
    const int index = xiaotai_json_get(&r->doc, object, key);
    if (index < 0) return XIAOTAI_ERR_NOT_FOUND;
    int64_t number;
    if (xiaotai_json_int(&r->doc, index, &number) != XIAOTAI_OK || number < 0 || number > (int64_t)max)
        return XIAOTAI_ERR_INVALID_ARG;
    *value = (uint32_t)number;
    return XIAOTAI_OK;
}

static xiaotai_err_t read_call(const reader_t *r, xiaotai_protocol_kind_t kind, xiaotai_protocol_call_t *call)
{
    xiaotai_err_t err = member_uint(r, r->object, "session", UINT32_MAX, &call->session);
    if (err != XIAOTAI_OK) return err == XIAOTAI_ERR_NOT_FOUND ? XIAOTAI_ERR_INVALID_ARG : err;
    if (kind == XIAOTAI_PROTOCOL_CALL_INCOMING &&
        (err = required_string(r, r->object, "peer", call->peer, sizeof call->peer)) != XIAOTAI_OK)
        return err;
    if (kind == XIAOTAI_PROTOCOL_CALL_REJECT &&
        (err = optional_string(r, r->object, "reason", call->reason, sizeof call->reason)) != XIAOTAI_OK)
        return err;
    return XIAOTAI_OK;
}

static xiaotai_err_t read_caption(const reader_t *r, xiaotai_protocol_caption_t *caption)
{
    uint32_t type = 1;
    xiaotai_err_t err = member_uint(r, r->object, "caption_type", 1U, &type);
    if (err != XIAOTAI_OK && err != XIAOTAI_ERR_NOT_FOUND) return err;
    caption->ai = type == 1U;
    if ((err = required_string(r, r->object, "text", caption->text, sizeof caption->text)) != XIAOTAI_OK)
        return err;
    if (xiaotai_json_bool(&r->doc, xiaotai_json_get(&r->doc, r->object, "is_final"), &caption->final) != XIAOTAI_OK)
        return XIAOTAI_ERR_INVALID_ARG;
    char word[16];
    if ((err = optional_string(r, r->object, "emotion", word, sizeof word)) != XIAOTAI_OK)
        return err == XIAOTAI_ERR_INVALID_SIZE ? XIAOTAI_ERR_INVALID_ARG : err; /* no word is that long */
    caption->emotion = xiaotai_protocol_emotion_find(word);
    /* A word the service does not have is refused, not shown as no emotion. */
    if (word[0] != '\0' && caption->emotion == XIAOTAI_PROTOCOL_EMOTION_NONE) return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_OK;
}

static xiaotai_err_t read_profile(const reader_t *r, xiaotai_protocol_profile_t *profile)
{
    const int hardware = xiaotai_json_get(&r->doc, r->object, "hardware");
    if (hardware < 0 || r->doc.tokens[hardware].type != XIAOTAI_JSON_OBJECT) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err;
    if ((err = required_string(r, hardware, "chip_model", profile->chip_model, sizeof profile->chip_model)) ||
        (err = required_string(r, hardware, "board_model", profile->board_model, sizeof profile->board_model)) ||
        (err = optional_string(r, hardware, "hw_rev", profile->hw_rev, sizeof profile->hw_rev)) ||
        (err = optional_string(r, r->object, "firmware_family", profile->firmware_family,
                               sizeof profile->firmware_family)) ||
        (err = required_string(r, r->object, "firmware_version", profile->firmware_version,
                               sizeof profile->firmware_version)))
        return err;
    /* The version is sent as its core; the build number goes beside it. */
    char core[XIAOTAI_PROTOCOL_VERSION_MAX];
    uint32_t build;
    if (xiaotai_protocol_version(profile->firmware_version, core, sizeof core, &build) != XIAOTAI_OK ||
        build != XIAOTAI_PROTOCOL_BUILD_RELEASE)
        return XIAOTAI_ERR_INVALID_ARG;
    err = member_uint(r, r->object, "build_number", XIAOTAI_PROTOCOL_BUILD_RELEASE, &profile->build_number);
    if (err == XIAOTAI_ERR_NOT_FOUND) return XIAOTAI_OK;
    profile->has_build = err == XIAOTAI_OK;
    return err;
}

xiaotai_err_t xiaotai_protocol_parse(const char *text, size_t length, xiaotai_protocol_frame_t *frame)
{
    if (frame == NULL) return XIAOTAI_ERR_INVALID_ARG;
    memset(frame, 0, sizeof *frame);
    if (text == NULL) return XIAOTAI_ERR_INVALID_ARG;
    if (length > XIAOTAI_PROTOCOL_FRAME_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_json_token_t tokens[XIAOTAI_PROTOCOL_TOKENS];
    size_t count = 0;
    reader_t r = {.object = 0};
    xiaotai_err_t err = xiaotai_json_parse(text, length, tokens, XIAOTAI_PROTOCOL_TOKENS, &count, &r.doc);
    if (err != XIAOTAI_OK) return err == XIAOTAI_ERR_INVALID_SIZE ? err : XIAOTAI_ERR_INVALID_ARG;
    if (tokens[0].type != XIAOTAI_JSON_OBJECT) return XIAOTAI_ERR_INVALID_ARG;
    char type[24];
    if ((err = member_string(&r, r.object, "type", type, sizeof type)) != XIAOTAI_OK)
        /* Longer than any known type is a type of someone else's. */
        return err == XIAOTAI_ERR_INVALID_SIZE ? XIAOTAI_ERR_NOT_SUPPORTED : XIAOTAI_ERR_INVALID_ARG;
    xiaotai_protocol_kind_t kind = XIAOTAI_PROTOCOL_NONE;
    for (size_t i = 1; i < KINDS; ++i)
        if (!strcmp(type, k_kinds[i])) kind = (xiaotai_protocol_kind_t)i;
    if (kind == XIAOTAI_PROTOCOL_NONE) return XIAOTAI_ERR_NOT_SUPPORTED;

    xiaotai_protocol_frame_t parsed;
    memset(&parsed, 0, sizeof parsed);
    parsed.kind = kind;
    if (kind == XIAOTAI_PROTOCOL_AI_CAPTION) err = read_caption(&r, &parsed.u.caption);
    else if (kind == XIAOTAI_PROTOCOL_DEVICE_PROFILE) err = read_profile(&r, &parsed.u.profile);
    else err = read_call(&r, kind, &parsed.u.call);
    if (err != XIAOTAI_OK) return err;
    *frame = parsed;
    return XIAOTAI_OK;
}

/* ------------------------------------------------------------------- writing */

/* A field holds a terminated string. */
static bool fits(const char *text, size_t capacity)
{
    return memchr(text, '\0', capacity) != NULL;
}

xiaotai_err_t xiaotai_protocol_write(const xiaotai_protocol_frame_t *frame, char *out, size_t capacity,
                                     size_t *length)
{
    if (length != NULL) *length = 0;
    if (out == NULL || capacity == 0U) return XIAOTAI_ERR_INVALID_ARG;
    out[0] = '\0';
    if (frame == NULL || frame->kind == XIAOTAI_PROTOCOL_NONE || (size_t)frame->kind >= KINDS)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_json_writer_t json;
    xiaotai_json_writer_init(&json, out, capacity);
    xiaotai_json_object_begin(&json, NULL);
    xiaotai_json_put_string(&json, "type", k_kinds[frame->kind]);
    if (frame->kind == XIAOTAI_PROTOCOL_AI_CAPTION) {
        const xiaotai_protocol_caption_t *c = &frame->u.caption;
        if (!fits(c->text, sizeof c->text) || c->text[0] == '\0' || (size_t)c->emotion > XIAOTAI_PROTOCOL_EMOTIONS)
            goto refuse;
        xiaotai_json_put_int(&json, "caption_type", c->ai ? 1 : 0);
        xiaotai_json_put_string(&json, "text", c->text);
        xiaotai_json_put_bool(&json, "is_final", c->final);
        if (c->emotion != XIAOTAI_PROTOCOL_EMOTION_NONE)
            xiaotai_json_put_string(&json, "emotion", k_emotions[c->emotion].word);
    } else if (frame->kind == XIAOTAI_PROTOCOL_DEVICE_PROFILE) {
        const xiaotai_protocol_profile_t *p = &frame->u.profile;
        char core[XIAOTAI_PROTOCOL_VERSION_MAX];
        uint32_t build;
        if (!fits(p->chip_model, sizeof p->chip_model) || !fits(p->board_model, sizeof p->board_model) ||
            !fits(p->hw_rev, sizeof p->hw_rev) || !fits(p->firmware_family, sizeof p->firmware_family) ||
            !fits(p->firmware_version, sizeof p->firmware_version) || !p->chip_model[0] || !p->board_model[0] ||
            xiaotai_protocol_version(p->firmware_version, core, sizeof core, &build) != XIAOTAI_OK ||
            build != XIAOTAI_PROTOCOL_BUILD_RELEASE || (p->has_build && p->build_number > XIAOTAI_PROTOCOL_BUILD_RELEASE))
            goto refuse;
        xiaotai_json_object_begin(&json, "hardware");
        xiaotai_json_put_string(&json, "chip_model", p->chip_model);
        xiaotai_json_put_string(&json, "board_model", p->board_model);
        if (p->hw_rev[0]) xiaotai_json_put_string(&json, "hw_rev", p->hw_rev);
        xiaotai_json_object_end(&json);
        if (p->firmware_family[0]) xiaotai_json_put_string(&json, "firmware_family", p->firmware_family);
        xiaotai_json_put_string(&json, "firmware_version", p->firmware_version);
        if (p->has_build) xiaotai_json_put_int(&json, "build_number", p->build_number);
    } else {
        const xiaotai_protocol_call_t *c = &frame->u.call;
        if (!fits(c->peer, sizeof c->peer) || !fits(c->reason, sizeof c->reason) ||
            (frame->kind == XIAOTAI_PROTOCOL_CALL_INCOMING && c->peer[0] == '\0'))
            goto refuse;
        xiaotai_json_put_int(&json, "session", c->session);
        if (frame->kind == XIAOTAI_PROTOCOL_CALL_INCOMING) xiaotai_json_put_string(&json, "peer", c->peer);
        if (frame->kind == XIAOTAI_PROTOCOL_CALL_REJECT && c->reason[0])
            xiaotai_json_put_string(&json, "reason", c->reason);
    }
    xiaotai_json_object_end(&json);
    size_t used = 0;
    /* Escaped control characters can make a caption longer than a frame. */
    if (xiaotai_json_writer_end(&json, &used) != XIAOTAI_OK || used > XIAOTAI_PROTOCOL_FRAME_MAX) {
        out[0] = '\0';
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    if (length != NULL) *length = used;
    return XIAOTAI_OK;
refuse:
    out[0] = '\0';
    return XIAOTAI_ERR_INVALID_ARG;
}
