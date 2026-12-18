// SPDX-License-Identifier: MIT
/* The AI conversation protocol: the start_session request as the service
 * reads it, the handshake reply (accepted, refused, other audio, another id),
 * captions of the AI and the user, the round methods, and what is refused. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/ai_wire.h"
#include "xiaotai/json.h"

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

static xiaotai_ai_wire_message_t m;

static void read_text(const char *text, const char *id) { xiaotai_ai_wire_read(text, strlen(text), id, &m); }

int main(void)
{
    CHECK(xiaotai_ai_wire_is_command(0x2100U) && xiaotai_ai_wire_is_command(0x2101U));
    CHECK(xiaotai_ai_wire_is_command(0x2100U << 1) && !xiaotai_ai_wire_is_command(0x2200U));

    char request[XIAOTAI_AI_WIRE_REQUEST_MAX];
    size_t length = 0;
    CHECK(xiaotai_ai_wire_start(request, sizeof request, "00000000deadbeef", "dev-1", "role-1", &length) ==
          XIAOTAI_OK);
    CHECK(length == strlen(request));
    xiaotai_json_token_t tokens[64];
    xiaotai_json_doc_t doc;
    size_t count = 0;
    CHECK(xiaotai_json_parse(request, length, tokens, 64, &count, &doc) == XIAOTAI_OK);
    CHECK(xiaotai_json_equals(&doc, xiaotai_json_find(&doc, 0, "method"), "start_session"));
    CHECK(xiaotai_json_equals(&doc, xiaotai_json_find(&doc, 0, "params.device_id"), "dev-1"));
    CHECK(xiaotai_json_equals(&doc, xiaotai_json_find(&doc, 0, "params.input_audio.codec"), "g711a"));
    int64_t rate = 0;
    CHECK(xiaotai_json_int(&doc, xiaotai_json_find(&doc, 0, "params.output_audio.sample_rate"), &rate) ==
              XIAOTAI_OK && rate == 8000);
    CHECK(xiaotai_ai_wire_start(request, 40, "00000000deadbeef", "dev-1", "role-1", &length) ==
          XIAOTAI_ERR_INVALID_SIZE);
    CHECK(xiaotai_ai_wire_start(request, sizeof request, "", "dev-1", "", &length) == XIAOTAI_ERR_INVALID_ARG);

    static const char ACCEPT[] =
        " {\"jsonrpc\":\"2.0\",\"id\":\"00000000deadbeef\",\"result\":{\"session_id\":\"s-1\","
        "\"input_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1},"
        "\"output_audio\":{\"codec\":\"alaw\",\"sample_rate\":8000,\"channels\":1}}}\n";
    read_text(ACCEPT, "00000000deadbeef");
    CHECK(m.kind == XIAOTAI_AI_WIRE_ACCEPTED);
    read_text(ACCEPT, "0000000000000001");
    CHECK(m.kind == XIAOTAI_AI_WIRE_OTHER_REPLY);
    read_text("{\"id\":\"1\",\"error\":{\"code\":-1}}", "1");
    CHECK(m.kind == XIAOTAI_AI_WIRE_REFUSED);
    read_text("{\"id\":\"1\",\"result\":{\"session_id\":\"s\",\"input_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,"
              "\"channels\":1},\"output_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1}}}",
              "1");
    CHECK(m.kind == XIAOTAI_AI_WIRE_UNSUPPORTED);
    read_text("{\"id\":\"1\",\"result\":{}}", "1");
    CHECK(m.kind == XIAOTAI_AI_WIRE_UNSUPPORTED);

    read_text("{\"jsonrpc\":\"2.0\",\"method\":\"caption\",\"params\":{\"caption_type\":1,\"text\":\"\\u4f60\\u597d\","
              "\"is_final\":true,\"emotion\":\"happy\",\"mode\":0}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_CAPTION && m.from_ai && m.final && !m.pieces);
    CHECK(!strcmp(m.text, "\xe4\xbd\xa0\xe5\xa5\xbd") && !strcmp(m.emotion, "happy") && !m.truncated);
    read_text("{\"method\":\"caption\",\"params\":{\"caption_type\":0,\"text\":\"hello\",\"is_final\":false,\"mode\":1}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_CAPTION && !m.from_ai && !m.final && m.pieces && !strcmp(m.text, "hello"));
    read_text("{\"method\":\"caption\",\"params\":{\"text\":\"no type\"}}", NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_INVALID);
    static char longer[XIAOTAI_AI_WIRE_TEXT_MAX + 80U];
    int at = snprintf(longer, sizeof longer, "{\"method\":\"caption\",\"params\":{\"caption_type\":1,\"text\":\"");
    memset(longer + at, 'a', XIAOTAI_AI_WIRE_TEXT_MAX);
    strcpy(longer + at + XIAOTAI_AI_WIRE_TEXT_MAX, "\"}}");
    read_text(longer, NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_CAPTION && m.truncated && !m.text[0]);

    read_text("{\"method\":\"round_start\"}", NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_ROUND_START);
    read_text("{\"method\":\"round_end\"}", NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_ROUND_END);
    read_text("{\"method\":\"interrupt\"}", NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_INTERRUPT);
    read_text(XIAOTAI_AI_WIRE_END_SESSION, NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_END);
    read_text("{\"method\":\"device_action\",\"params\":{}}", NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD);
    read_text("[1,2]", NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_INVALID);
    read_text("{\"method\":", NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_INVALID);
    printf("core_ai_wire: all checks passed\n");
    return 0;
}
