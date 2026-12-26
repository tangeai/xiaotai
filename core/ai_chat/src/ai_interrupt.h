// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/ai_wire.h"
#include "xiaotai/json.h"
#include <string.h>

/* Called only after ai_wire_read matched the request and accepted both
 * audio profiles. Keep the wire token out of UI snapshots, logs and URLs.
 * Re-encode with the common JSON writer, including quotes and escapes. */
static inline size_t ai_wire_interrupt_for_reply(const uint8_t *data, size_t size,
                                                 uint8_t *out, size_t capacity)
{
    xiaotai_json_token_t tokens[XIAOTAI_AI_WIRE_TOKENS];
    xiaotai_json_doc_t doc;
    size_t count = 0;
    if (!data || !out) return 0;
    while (size && data[size-1] <= 0x20U) --size;
    if (!size || xiaotai_json_parse((const char *)data, size, tokens, XIAOTAI_AI_WIRE_TOKENS, &count, &doc))
        return 0;
    int result = xiaotai_json_get(&doc, 0, "result");
    int index = result >= 0 ? xiaotai_json_get(&doc, result, "session_id") : -1;
    if (index < 0 || tokens[index].type != XIAOTAI_JSON_STRING) return 0;
    char id[XIAOTAI_AI_WIRE_REQUEST_MAX];
    size_t n = 0;
    size_t length = 0;
    if (xiaotai_json_string(&doc, index, id, sizeof id, &n) == XIAOTAI_OK && n && strlen(id) == n) {
        xiaotai_json_writer_t w;
        xiaotai_json_writer_init(&w, (char *)out, capacity);
        xiaotai_json_object_begin(&w, NULL);
        xiaotai_json_put_string(&w, "jsonrpc", "2.0");
        xiaotai_json_put_string(&w, "method", "interrupt");
        xiaotai_json_object_begin(&w, "params");
        xiaotai_json_put_string(&w, "session_id", id);
        xiaotai_json_object_end(&w);
        xiaotai_json_object_end(&w);
        if (xiaotai_json_writer_end(&w, &length)) length = 0;
    }
    for (size_t i = 0; i < sizeof id; ++i) ((volatile char *)id)[i] = 0;
    return length;
}
