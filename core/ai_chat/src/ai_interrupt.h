// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/ai_wire.h"
#include "xiaotai/json.h"
#include <string.h>

/* Only the live owner borrows this scratch space. No pointer is retained.
 * The caller clears the encoded packet after transferring it to the session. */
typedef struct {
    xiaotai_json_token_t tokens[XIAOTAI_AI_WIRE_TOKENS];
    char id[XIAOTAI_AI_WIRE_REQUEST_MAX];
    uint8_t packet[XIAOTAI_AI_WIRE_REQUEST_MAX];
    size_t size;
} ai_turn_workspace_t;

void ai_wire_read_turn(const char *text, size_t size, const char *request_id,
                       xiaotai_ai_wire_message_t *out, ai_turn_workspace_t *turn);

static inline size_t ai_wire_interrupt(const xiaotai_json_doc_t *doc, int index, char *id,
                                       uint8_t *out, size_t capacity)
{
    size_t n = 0;
    size_t length = 0;
    if (xiaotai_json_string(doc, index, id, XIAOTAI_AI_WIRE_REQUEST_MAX, &n) == XIAOTAI_OK && n && strlen(id) == n) {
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
    for (size_t i = 0; i < XIAOTAI_AI_WIRE_REQUEST_MAX; ++i) ((volatile char *)id)[i] = 0;
    return length;
}
