// SPDX-License-Identifier: MIT
/* xiaotai/ai_wire.h over the common JSON library. */
#include "xiaotai/ai_wire.h"

#include <string.h>

#include "xiaotai/json.h"

static const char CODEC[] = "g711a";
static const char ALIAS[] = "alaw";
#define RATE 8000

bool xiaotai_ai_wire_is_command(uint32_t word)
{
    return ((word >> 1) & 0x7fffU) == XIAOTAI_AI_WIRE_COMMAND || (word & 0xfffeU) == XIAOTAI_AI_WIRE_COMMAND;
}

static void put_audio(xiaotai_json_writer_t *w, const char *key)
{
    xiaotai_json_object_begin(w, key);
    xiaotai_json_put_string(w, "codec", CODEC);
    xiaotai_json_put_int(w, "sample_rate", RATE);
    xiaotai_json_put_int(w, "channels", 1);
    xiaotai_json_object_end(w);
}

xiaotai_err_t xiaotai_ai_wire_start(char *out, size_t capacity, const char *request_id, const char *device_id,
                                    const char *role, size_t *length)
{
    if (!out || !capacity || !request_id || !request_id[0] || !device_id || !device_id[0] || !role)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_json_writer_t w;
    xiaotai_json_writer_init(&w, out, capacity);
    xiaotai_json_object_begin(&w, NULL);
    xiaotai_json_put_string(&w, "jsonrpc", "2.0");
    xiaotai_json_put_string(&w, "id", request_id);
    xiaotai_json_put_string(&w, "method", "start_session");
    xiaotai_json_object_begin(&w, "params");
    xiaotai_json_put_string(&w, "device_id", device_id);
    xiaotai_json_put_string(&w, "role_id", role);
    put_audio(&w, "input_audio");
    put_audio(&w, "output_audio");
    xiaotai_json_object_end(&w);
    xiaotai_json_object_end(&w);
    const xiaotai_err_t err = xiaotai_json_writer_end(&w, length);
    if (err != XIAOTAI_OK) out[0] = '\0';
    return err;
}

/* G.711 at 8 kHz, mono, in the reply's audio object at index. */
static bool g711(const xiaotai_json_doc_t *doc, int index)
{
    if (index < 0 || doc->tokens[index].type != XIAOTAI_JSON_OBJECT) return false;
    const int codec = xiaotai_json_get(doc, index, "codec");
    int64_t rate = 0, channels = 0;
    return (xiaotai_json_equals(doc, codec, CODEC) || xiaotai_json_equals(doc, codec, ALIAS)) &&
           xiaotai_json_int(doc, xiaotai_json_get(doc, index, "sample_rate"), &rate) == XIAOTAI_OK && rate == RATE &&
           xiaotai_json_int(doc, xiaotai_json_get(doc, index, "channels"), &channels) == XIAOTAI_OK && channels == 1;
}

/* Ends out at length, dropping a last character that is not complete. */
static size_t utf8_cut(char *out, size_t length)
{
    size_t end = length;
    while (end && ((unsigned char)out[end - 1U] & 0xc0U) == 0x80U) --end;
    if (end && (unsigned char)out[end - 1U] >= 0xc0U) {
        const unsigned char lead = (unsigned char)out[end - 1U];
        const size_t need = lead >= 0xf0U ? 4U : lead >= 0xe0U ? 3U : 2U;
        if (length - (end - 1U) < need) length = end - 1U;
    }
    out[length] = '\0';
    return length;
}

static void caption(const xiaotai_json_doc_t *doc, int params, xiaotai_ai_wire_message_t *out)
{
    int64_t type = 0, mode = 0;
    if (params < 0 || doc->tokens[params].type != XIAOTAI_JSON_OBJECT ||
        xiaotai_json_int(doc, xiaotai_json_get(doc, params, "caption_type"), &type) != XIAOTAI_OK)
        return;
    const int text = xiaotai_json_get(doc, params, "text");
    if (text < 0 || doc->tokens[text].type != XIAOTAI_JSON_STRING) return;
    size_t length = 0;
    const xiaotai_err_t got = xiaotai_json_string(doc, text, out->text, sizeof out->text, &length);
    if (got == XIAOTAI_ERR_INVALID_SIZE) {
        /* Longer than any subtitle: counted as cut, nothing of it kept. */
        out->text[0] = '\0';
        out->truncated = true;
    } else if (got != XIAOTAI_OK) {
        out->text[0] = '\0';
        return;
    } else {
        (void)utf8_cut(out->text, length);
    }
    out->from_ai = type == 1;
    (void)xiaotai_json_bool(doc, xiaotai_json_get(doc, params, "is_final"), &out->final);
    out->pieces = xiaotai_json_int(doc, xiaotai_json_get(doc, params, "mode"), &mode) == XIAOTAI_OK && mode == 1;
    const int emotion = xiaotai_json_get(doc, params, "emotion");
    size_t emotion_length = 0;
    if (emotion >= 0 && doc->tokens[emotion].type == XIAOTAI_JSON_STRING &&
        xiaotai_json_string(doc, emotion, out->emotion, sizeof out->emotion, &emotion_length) != XIAOTAI_OK)
        out->emotion[0] = '\0';
    out->kind = XIAOTAI_AI_WIRE_CAPTION;
}

void xiaotai_ai_wire_read(const char *text, size_t size, const char *request_id, xiaotai_ai_wire_message_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!text) return;
    while (size && (unsigned char)text[0] <= 0x20U) {
        ++text;
        --size;
    }
    while (size && (unsigned char)text[size - 1U] <= 0x20U) --size;
    xiaotai_json_token_t tokens[XIAOTAI_AI_WIRE_TOKENS];
    size_t count = 0;
    xiaotai_json_doc_t doc;
    if (xiaotai_json_parse(text, size, tokens, XIAOTAI_AI_WIRE_TOKENS, &count, &doc) != XIAOTAI_OK ||
        tokens[0].type != XIAOTAI_JSON_OBJECT)
        return;
    const int method = xiaotai_json_get(&doc, 0, "method");
    if (method < 0) {
        /* A reply. */
        const int id = xiaotai_json_get(&doc, 0, "id");
        if (!request_id || !request_id[0] || !xiaotai_json_equals(&doc, id, request_id)) {
            out->kind = XIAOTAI_AI_WIRE_OTHER_REPLY;
        } else if (xiaotai_json_get(&doc, 0, "error") >= 0) {
            out->kind = XIAOTAI_AI_WIRE_REFUSED;
        } else {
            const int result = xiaotai_json_get(&doc, 0, "result");
            const int session = result >= 0 ? xiaotai_json_get(&doc, result, "session_id") : -1;
            const bool named = session >= 0 && doc.tokens[session].type == XIAOTAI_JSON_STRING &&
                               doc.tokens[session].end > doc.tokens[session].start + 2U;
            out->kind = named && g711(&doc, xiaotai_json_get(&doc, result, "input_audio")) &&
                                g711(&doc, xiaotai_json_get(&doc, result, "output_audio"))
                            ? XIAOTAI_AI_WIRE_ACCEPTED
                            : XIAOTAI_AI_WIRE_UNSUPPORTED;
        }
        return;
    }
    if (doc.tokens[method].type != XIAOTAI_JSON_STRING) return;
    if (xiaotai_json_equals(&doc, method, "caption")) caption(&doc, xiaotai_json_get(&doc, 0, "params"), out);
    else if (xiaotai_json_equals(&doc, method, "round_start")) out->kind = XIAOTAI_AI_WIRE_ROUND_START;
    else if (xiaotai_json_equals(&doc, method, "round_end")) out->kind = XIAOTAI_AI_WIRE_ROUND_END;
    else if (xiaotai_json_equals(&doc, method, "interrupt")) out->kind = XIAOTAI_AI_WIRE_INTERRUPT;
    else if (xiaotai_json_equals(&doc, method, "end_session")) out->kind = XIAOTAI_AI_WIRE_END;
    else out->kind = XIAOTAI_AI_WIRE_METHOD;
}
