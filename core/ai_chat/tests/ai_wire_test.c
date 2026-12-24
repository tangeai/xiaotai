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
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_UNKNOWN && !m.reply_required);
    read_text("[1,2]", NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_INVALID);
    read_text("{\"method\":", NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_INVALID);

    /* Tool call: device_action calling WeChat contact (int id, audio). */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_contact\",\"arguments\":{"
              "\"contact_name\":\"爸爸\",\"channel\":\"wechat\",\"call_type\":\"audio\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_CALL_CONTACT);
    CHECK(m.reply_required && m.id_kind == XIAOTAI_AI_WIRE_ID_INT && m.id_int == 7);
    CHECK(m.channel == XIAOTAI_AI_WIRE_CHANNEL_WECHAT && m.media == XIAOTAI_AI_WIRE_MEDIA_AUDIO);
    CHECK(!strcmp(m.target_name, "爸爸") && !m.target_id[0]);

    char reply[XIAOTAI_AI_WIRE_RESPONSE_MAX];
    size_t rlen = 0U;
    CHECK(xiaotai_ai_wire_tool_reply(reply, sizeof reply, &m, true, 0, "ok", "正在呼叫爸爸", "wechat_voip", NULL,
                                     "爸爸", &rlen) == XIAOTAI_OK);
    CHECK(rlen == strlen(reply));
    CHECK(xiaotai_json_parse(reply, rlen, tokens, 64, &count, &doc) == XIAOTAI_OK);
    int64_t rid = 0;
    bool rok = false;
    CHECK(xiaotai_json_int(&doc, xiaotai_json_get(&doc, 0, "id"), &rid) == XIAOTAI_OK && rid == 7);
    CHECK(xiaotai_json_bool(&doc, xiaotai_json_find(&doc, 0, "result.ok"), &rok) == XIAOTAI_OK && rok);
    CHECK(xiaotai_json_equals(&doc, xiaotai_json_find(&doc, 0, "result.contact_type"), "wechat_voip"));
    CHECK(xiaotai_json_equals(&doc, xiaotai_json_find(&doc, 0, "result.matched_name"), "爸爸"));
    CHECK(xiaotai_ai_wire_tool_reply(reply, 12U, &m, true, 0, "ok", "msg", NULL, NULL, NULL, &rlen) ==
          XIAOTAI_ERR_INVALID_SIZE && !reply[0]);

    /* Tool call: call_wechat action defaults channel to WeChat, omitted media to DEFAULT. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"tool-wx\",\"method\":\"device_action\","
              "\"params\":{\"action\":\"call_wechat\",\"data\":{\"target\":\"  妈妈  \"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_CALL_CONTACT);
    CHECK(m.reply_required && m.id_kind == XIAOTAI_AI_WIRE_ID_STRING && !strcmp(m.id_str, "tool-wx"));
    CHECK(m.channel == XIAOTAI_AI_WIRE_CHANNEL_WECHAT && m.media == XIAOTAI_AI_WIRE_MEDIA_DEFAULT);
    CHECK(!strcmp(m.target_name, "妈妈"));

    /* Tool call: MCP tools/call calling device contact with video and target_id. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"mcp-1\",\"method\":\"tools/call\","
              "\"params\":{\"name\":\"call_device\",\"arguments\":{"
              "\"name\":\"客厅\",\"target_id\":\"dev-1\",\"channel\":\"device\",\"media\":\"video\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_CALL_CONTACT);
    CHECK(m.channel == XIAOTAI_AI_WIRE_CHANNEL_DEVICE && m.media == XIAOTAI_AI_WIRE_MEDIA_VIDEO);
    CHECK(!strcmp(m.target_name, "客厅") && !strcmp(m.target_id, "dev-1"));

    /* params.name ("call_contact") must NOT bleed into target_name when arguments has no contact. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"no-target\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_contact\",\"arguments\":{}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_INVALID);

    /* Legacy call_intent notification has reply_required == false. */
    read_text("{\"jsonrpc\":\"2.0\",\"method\":\"call_intent\",\"params\":{\"contact_name\":\"客厅\"}}", NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_CALL_CONTACT);
    CHECK(!m.reply_required && m.id_kind == XIAOTAI_AI_WIRE_ID_NONE && !strcmp(m.target_name, "客厅"));
    CHECK(xiaotai_ai_wire_tool_reply(reply, sizeof reply, &m, true, 0, "ok", "ok", NULL, NULL, NULL, &rlen) ==
          XIAOTAI_ERR_INVALID_ARG);

    /* Tool call: join_room / room_join_by_code with leading zeros, with and without password. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"rm-1\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"room_join_by_code\",\"arguments\":{\"room_code\":\"007123\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_JOIN_ROOM);
    CHECK(m.reply_required && !strcmp(m.room_code, "007123") && !m.room_password[0]);

    read_text("{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/call\","
              "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_JOIN_ROOM);
    CHECK(m.id_kind == XIAOTAI_AI_WIRE_ID_INT && m.id_int == 9);
    CHECK(!strcmp(m.room_code, "631578") && !strcmp(m.room_password, "0429"));

    /* Invalid room codes & passwords rejected strictly. */
    const char *bad_rooms[] = {
        "{\"jsonrpc\":\"2.0\",\"id\":\"b1\",\"method\":\"device_action\",\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"12345\"}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"b2\",\"method\":\"device_action\",\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"1234567\"}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"b3\",\"method\":\"device_action\",\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"63157a\"}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"b4\",\"method\":\"device_action\",\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":631578}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"b5\",\"method\":\"device_action\",\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"123\"}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"b6\",\"method\":\"device_action\",\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"12ab\"}}}",
    };
    for (size_t i = 0U; i < sizeof(bad_rooms) / sizeof(bad_rooms[0]); ++i) {
        read_text(bad_rooms[i], NULL);
        CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_INVALID);
    }

    /* Security redline: voice hangup, voice leave_room, create_room, ptt, reset strictly FORBIDDEN. */
    const char *forbidden_actions[] = {
        "hangup", "end_call", "call_hangup", "hangup_call", "voip_hangup",
        "leave_room", "exit_room", "room_leave", "room_exit", "create_room",
        "room_ptt", "factory_reset", "provisioning",
    };
    for (size_t i = 0U; i < sizeof(forbidden_actions) / sizeof(forbidden_actions[0]); ++i) {
        char buf[256];
        snprintf(buf, sizeof buf,
                 "{\"jsonrpc\":\"2.0\",\"id\":\"f-%zu\",\"method\":\"device_action\","
                 "\"params\":{\"name\":\"%s\",\"arguments\":{}}}",
                 i, forbidden_actions[i]);
        read_text(buf, NULL);
        CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_FORBIDDEN && m.reply_required);
        snprintf(buf, sizeof buf, "{\"jsonrpc\":\"2.0\",\"id\":\"d-%zu\",\"method\":\"%s\",\"params\":{}}",
                 i, forbidden_actions[i]);
        read_text(buf, NULL);
        CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_FORBIDDEN && m.reply_required);
    }
    CHECK(xiaotai_ai_wire_tool_reply(reply, sizeof reply, &m, false, -32003, "forbidden", "不允许语音挂断",
                                     NULL, NULL, NULL, &rlen) == XIAOTAI_OK);
    CHECK(xiaotai_json_parse(reply, rlen, tokens, 64, &count, &doc) == XIAOTAI_OK);
    int64_t ecode = 0;
    bool eok = true;
    CHECK(xiaotai_json_int(&doc, xiaotai_json_find(&doc, 0, "error.code"), &ecode) == XIAOTAI_OK && ecode == -32003);
    CHECK(xiaotai_json_bool(&doc, xiaotai_json_find(&doc, 0, "error.data.ok"), &eok) == XIAOTAI_OK && !eok);
    CHECK(xiaotai_json_equals(&doc, xiaotai_json_find(&doc, 0, "error.data.status"), "forbidden"));

    /* Unknown tool action stays UNKNOWN. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"u1\",\"method\":\"device_action\",\"params\":{\"name\":\"dance\"}}", NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_UNKNOWN && m.reply_required);

    /* P1: call_device strictly restricts to DEVICE channel; conflicting channel rejected. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"cd-1\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_device\",\"arguments\":{\"contact_name\":\"客厅\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_CALL_CONTACT &&
          m.channel == XIAOTAI_AI_WIRE_CHANNEL_DEVICE);
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"cd-bad\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_device\",\"arguments\":{\"contact_name\":\"妈妈\",\"channel\":\"wechat\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_INVALID);
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"cw-bad\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_wechat\",\"arguments\":{\"contact_name\":\"客厅\",\"channel\":\"device\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_INVALID);

    /* P1: Forbidden action has highest priority (cannot be bypassed by another action key). */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"fb-1\",\"method\":\"device_action\","
              "\"params\":{\"action\":\"call_contact\",\"name\":\"hangup\",\"arguments\":{\"contact_name\":\"客厅\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_FORBIDDEN);
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"fb-2\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"action\":\"leave_room\",\"contact_name\":\"客厅\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_FORBIDDEN);

    /* P1: Forbidden prefix variants return FORBIDDEN (not UNKNOWN). */
    const char *forbidden_variants[] = {
        "hangup_wechat", "hang_up_now", "end_call_active", "call_hangup_force",
        "leave_room_now", "exit_room_all", "room_leave_force", "room_exit_now", "quit_room_123",
    };
    for (size_t i = 0U; i < sizeof(forbidden_variants) / sizeof(forbidden_variants[0]); ++i) {
        char buf[256];
        snprintf(buf, sizeof buf,
                 "{\"jsonrpc\":\"2.0\",\"id\":\"fv-%zu\",\"method\":\"device_action\","
                 "\"params\":{\"name\":\"%s\",\"arguments\":{}}}",
                 i, forbidden_variants[i]);
        read_text(buf, NULL);
        CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_FORBIDDEN && m.reply_required);
    }

    /* P1: Invalid JSON-RPC id types (bool/object/array/float/empty/oversized) MUST be rejected,
     * never silently degraded into an executable notification. */
    const char *bad_ids[] = {
        "{\"jsonrpc\":\"2.0\",\"id\":true,\"method\":\"device_action\",\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":{},\"method\":\"device_action\",\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":[1],\"method\":\"device_action\",\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":1.5,\"method\":\"device_action\",\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"\",\"method\":\"device_action\",\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":null,\"method\":\"device_action\",\"params\":{\"name\":\"call_contact\",\"arguments\":{\"contact_name\":\"客厅\"}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":true,\"method\":\"call_intent\",\"params\":{\"contact_name\":\"客厅\"}}",
        "{\"jsonrpc\":\"2.0\",\"id\":{},\"method\":\"ai_call_intent\",\"params\":{\"contact_name\":\"客厅\"}}",
        "{\"jsonrpc\":\"2.0\",\"id\":\"\",\"method\":\"call_intent\",\"params\":{\"contact_name\":\"客厅\"}}",
    };
    for (size_t i = 0U; i < sizeof(bad_ids) / sizeof(bad_ids[0]); ++i) {
        read_text(bad_ids[i], NULL);
        CHECK(m.kind == XIAOTAI_AI_WIRE_METHOD && m.tool_kind == XIAOTAI_AI_WIRE_TOOL_INVALID && !m.reply_required);
    }

    printf("core_ai_wire: all checks passed\n");
    return 0;
}
