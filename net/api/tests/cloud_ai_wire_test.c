// SPDX-License-Identifier: MIT
/* The AI conversation protocol: the start_session request as the service
 * reads it, the handshake reply (accepted, refused, other audio, another id),
 * captions of the AI and the user, the round methods, and what is refused. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/cloud_ai_wire.h"
#include "xiaotai/json.h"

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

static xiaotai_cloud_ai_message m;

static void read_text(const char *text, const char *id)
{
    xiaotai_cloud_ai_scratch_t scratch;
    xiaotai_err_t err = xiaotai_cloud_ai_read(text, strlen(text), id, 0, &scratch, &m, NULL);
    CHECK(err == (m.kind ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_RESPONSE));
}

static void *handshake(void *arg)
{
    const xiaotai_cloud_ai_audio_t audio = *(xiaotai_cloud_ai_audio_t *)arg;
    xiaotai_cloud_ai_scratch_t scratch;
    xiaotai_cloud_ai_message msg;
    xiaotai_cloud_ai_packet pkt;
    const char *codec = audio ? "opus" : "g711a";
    int rate = audio ? 16000 : 8000;
    char text[512];
    snprintf(text, sizeof text,
             "{\"id\":\"1\",\"result\":{\"session_id\":\"secret-%d\","
             "\"input_audio\":{\"codec\":\"%s\",\"sample_rate\":%d,\"channels\":1},"
             "\"output_audio\":{\"codec\":\"%s\",\"sample_rate\":%d,\"channels\":1}}}",
             rate, codec, rate, audio ? codec : "alaw", rate);
    for (int i = 0; i < 100; ++i) {
        CHECK(!xiaotai_cloud_ai_start("1", "dev", i % 2 ? NULL : "", audio, &pkt));
        CHECK(pkt.word == 0x2100 && pkt.size && strstr((char *)pkt.payload, "\"role_id\":\"\""));
        CHECK(strstr((char *)pkt.payload, codec));
        memset(&scratch, 0xa5, sizeof scratch);
        CHECK(!xiaotai_cloud_ai_read(text, strlen(text), "1", audio, &scratch, &msg, &pkt));
        CHECK(msg.kind == XIAOTAI_CLOUD_AI_ACCEPTED && pkt.word == 0x2100 && pkt.size == strlen((char *)pkt.payload));
        CHECK(strstr((char *)pkt.payload, audio ? "secret-16000" : "secret-8000"));
        CHECK(strstr((char *)pkt.payload, "\"method\":\"interrupt\""));
        for (size_t j = 0; j + 6 <= sizeof scratch; ++j)
            CHECK(memcmp((char *)&scratch + j, "secret", 6));
        CHECK(!xiaotai_cloud_ai_read(text, strlen(text), "1", !audio, &scratch, &msg, &pkt));
        CHECK(msg.kind == XIAOTAI_CLOUD_AI_UNSUPPORTED && !pkt.size);
    }
    CHECK(xiaotai_cloud_ai_read(text, strlen(text), "1", 2, &scratch, &msg, &pkt) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(!msg.kind && !pkt.size);
    return NULL;
}

_Static_assert(XIAOTAI_CLOUD_AI_SOUND_MISSING == 2 && XIAOTAI_CLOUD_AI_SOUND_TYPE == 3 &&
               XIAOTAI_CLOUD_AI_SOUND_RANGE == 4 && XIAOTAI_CLOUD_AI_SOUND_CONFLICT == 5,
               "sound error codes must stay distinct and stable");
#define SOUND_FIELD_TYPE(field, type) \
    _Static_assert(_Generic(((xiaotai_cloud_ai_sound){0}).field, type: 1, default: 0), #field)
SOUND_FIELD_TYPE(has_volume, bool);
SOUND_FIELD_TYPE(volume, uint8_t);
SOUND_FIELD_TYPE(has_muted, bool);
SOUND_FIELD_TYPE(muted, bool);
#undef SOUND_FIELD_TYPE

static void sound_tools(void)
{
    xiaotai_cloud_ai_sound sound;
    xiaotai_cloud_ai_packet packet;
    const char *json = (const char *)packet.payload;
    read_text("{\"id\":1,\"method\":\"device_action\",\"params\":{\"action\":\"set_volume\","
              "\"data\":{\"volume\":0}}}", NULL);
    CHECK(xiaotai_cloud_ai_sound_args(&m, &sound) == XIAOTAI_CLOUD_AI_SOUND_VALID);
    CHECK(sound.has_volume && sound.volume == 0 && !sound.has_muted);
    CHECK(!xiaotai_cloud_ai_sound_reply(&m, 0, "ok", "done", &sound, &packet));
    CHECK(strstr(json, "\"volume\":0") && !strstr(json, "muted"));

    read_text("{\"id\":\"x\",\"method\":\"tools/call\",\"params\":{\"name\":\"set_volume\","
              "\"arguments\":{\"volume\":100}}}", NULL);
    CHECK(xiaotai_cloud_ai_sound_args(&m, &sound) == XIAOTAI_CLOUD_AI_SOUND_VALID);
    CHECK(sound.has_volume && sound.volume == 100);
    sound.has_muted = true;
    sound.muted = false;
    CHECK(!xiaotai_cloud_ai_sound_reply(&m, 0, "ok", "done", &sound, &packet));
    CHECK(!strcmp(json, "{\"jsonrpc\":\"2.0\",\"id\":\"x\",\"result\":{\"ok\":true,\"status\":\"ok\","
                        "\"message\":\"done\",\"volume\":100,\"muted\":false}}"));
    CHECK(xiaotai_cloud_ai_sound_reply(&m, 0, "ok", "done", NULL, &packet) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(!packet.size);
    sound.volume = 101;
    CHECK(xiaotai_cloud_ai_sound_reply(&m, 0, "ok", "done", &sound, &packet) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(!packet.size);
    CHECK(!xiaotai_cloud_ai_sound_reply(&m, -32012, "failed", "failed", &sound, &packet));
    CHECK(strstr(json, "\"code\":-32012") && strstr(json, "\"ok\":false") && !strstr(json, "result"));

    read_text("{\"id\":3,\"method\":\"mute\"}", NULL);
    CHECK(xiaotai_cloud_ai_sound_args(&m, &sound) == XIAOTAI_CLOUD_AI_SOUND_VALID);
    CHECK(!sound.has_volume && sound.has_muted && sound.muted);
    CHECK(!xiaotai_cloud_ai_sound_reply(&m, 0, "ok", "done", &sound, &packet));
    CHECK(strstr(json, "\"muted\":true") && !strstr(json, "volume"));
    read_text("{\"method\":\"unmute\"}", NULL);
    CHECK(xiaotai_cloud_ai_sound_args(&m, &sound) == XIAOTAI_CLOUD_AI_SOUND_VALID);
    CHECK(sound.has_muted && !sound.muted && !sound.has_volume);
    read_text("{\"method\":\"device_action\",\"params\":{\"action\":\"unmute\",\"data\":{}}}", NULL);
    CHECK(xiaotai_cloud_ai_sound_args(&m, &sound) == XIAOTAI_CLOUD_AI_SOUND_VALID);
    CHECK(sound.has_muted && !sound.muted && !sound.has_volume);
    read_text("{\"method\":\"tools/call\",\"params\":{\"name\":\"set_mute\",\"arguments\":{\"muted\":false}}}", NULL);
    CHECK(xiaotai_cloud_ai_sound_args(&m, &sound) == XIAOTAI_CLOUD_AI_SOUND_VALID);
    CHECK(sound.has_muted && !sound.muted);

    read_text("{\"method\":\"volume\",\"params\":{\"volume\":42}}", NULL);
    CHECK(xiaotai_cloud_ai_sound_args(&m, &sound) == XIAOTAI_CLOUD_AI_SOUND_VALID);
    CHECK(sound.has_volume && sound.volume == 42 && !sound.has_muted);
    read_text("{\"method\":\"device_action\",\"params\":{\"action\":\"mute\",\"muted\":false}}", NULL);
    CHECK(xiaotai_cloud_ai_sound_args(&m, &sound) == XIAOTAI_CLOUD_AI_SOUND_VALID);
    CHECK(sound.has_muted && !sound.muted && !sound.has_volume);

    static const struct {
        const char *text;
        xiaotai_cloud_ai_sound_status expected;
    } cases[] = {
        {"{\"method\":\"SET_VOLUME\",\"params\":{\"volume\":42}}", XIAOTAI_CLOUD_AI_SOUND_NONE},
        {"{\"method\":\"device_action\",\"params\":{\"action\":\"Mute\"}}", XIAOTAI_CLOUD_AI_SOUND_NONE},
        {"{\"method\":\"tools/call\",\"params\":{\"name\":\"Unmute\"}}", XIAOTAI_CLOUD_AI_SOUND_NONE},
        {"{\"method\":\"Set_Mute\",\"params\":{\"muted\":true}}", XIAOTAI_CLOUD_AI_SOUND_NONE},
        {"{\"method\":\"mute\",\"params\":{\"action\":\"unmute\"}}", XIAOTAI_CLOUD_AI_SOUND_CONFLICT},
        {"{\"method\":\"device_action\",\"params\":{\"action\":\"mute\",\"action\":\"mute\"}}",
         XIAOTAI_CLOUD_AI_SOUND_CONFLICT},
        {"{\"method\":\"set_volume\",\"params\":{\"volume\":2,\"args\":{\"volume\":3}}}",
         XIAOTAI_CLOUD_AI_SOUND_CONFLICT},
        {"{\"method\":\"caption\",\"params\":{\"caption_type\":0,\"text\":\"set_volume\"}}", XIAOTAI_CLOUD_AI_SOUND_NONE},
        {"{\"method\":\"chat\",\"params\":{\"text\":\"mute\"}}", XIAOTAI_CLOUD_AI_SOUND_NONE},
        {"{\"method\":\"set_volume\"}", XIAOTAI_CLOUD_AI_SOUND_MISSING},
        {"{\"method\":\"set_mute\"}", XIAOTAI_CLOUD_AI_SOUND_MISSING},
        {"{\"method\":\"set_volume\",\"params\":{\"volume\":-1}}", XIAOTAI_CLOUD_AI_SOUND_RANGE},
        {"{\"method\":\"set_volume\",\"params\":{\"volume\":101}}", XIAOTAI_CLOUD_AI_SOUND_RANGE},
        {"{\"method\":\"set_volume\",\"params\":{\"volume\":0.5}}", XIAOTAI_CLOUD_AI_SOUND_TYPE},
        {"{\"method\":\"set_volume\",\"params\":{\"volume\":\"0\"}}", XIAOTAI_CLOUD_AI_SOUND_TYPE},
        {"{\"method\":\"mute\",\"params\":{\"muted\":1}}", XIAOTAI_CLOUD_AI_SOUND_TYPE},
        {"{\"method\":\"mute\",\"params\":{\"muted\":\"true\"}}", XIAOTAI_CLOUD_AI_SOUND_TYPE},
        {"{\"method\":\"mute\",\"params\":{\"arguments\":null}}", XIAOTAI_CLOUD_AI_SOUND_TYPE},
        {"{\"method\":\"set_volume\",\"params\":{\"volume\":1,\"volume\":2}}", XIAOTAI_CLOUD_AI_SOUND_CONFLICT},
        {"{\"method\":\"unmute\",\"params\":{\"muted\":true}}", XIAOTAI_CLOUD_AI_SOUND_CONFLICT},
        {"{\"id\":4,\"method\":\"set_mute\",\"params\":{\"muted\":null}}", XIAOTAI_CLOUD_AI_SOUND_TYPE},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        read_text(cases[i].text, NULL);
        CHECK(xiaotai_cloud_ai_sound_args(&m, &sound) == cases[i].expected);
        CHECK(!sound.has_volume && !sound.has_muted);
    }
    CHECK(!xiaotai_cloud_ai_sound_reply(&m, -32602, "invalid_params", "bad", NULL, &packet));
    CHECK(!strcmp(json, "{\"jsonrpc\":\"2.0\",\"id\":4,\"error\":{\"code\":-32602,\"message\":\"bad\","
                        "\"data\":{\"status\":\"invalid_params\",\"ok\":false}}}"));
}

int main(void)
{
    sound_tools();
    CHECK(xiaotai_cloud_ai_is_command(0x2100U) && xiaotai_cloud_ai_is_command(0x2101U));
    CHECK(xiaotai_cloud_ai_is_command(0x2100U << 1) && !xiaotai_cloud_ai_is_command(0x2200U));

    pthread_t threads[2];
    xiaotai_cloud_ai_audio_t modes[] = {XIAOTAI_CLOUD_AI_G711A_8KHZ, XIAOTAI_CLOUD_AI_OPUS_16KHZ};
    for (int i = 0; i < 2; i++) CHECK(!pthread_create(&threads[i], NULL, handshake, &modes[i]));
    for (int i = 0; i < 2; i++) CHECK(!pthread_join(threads[i], NULL));
    xiaotai_cloud_ai_packet packet;
    CHECK(!xiaotai_cloud_ai_submit(&packet) && strstr((char *)packet.payload, "submit_speech"));
    CHECK(!xiaotai_cloud_ai_end(&packet) && packet.size);
    read_text((char *)packet.payload, NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_END);
    xiaotai_cloud_ai_scratch_t scratch;
    char many[256] = "{\"padding\":[";
    for (int i = 0; i < 96; i++) strcat(many, "0,");
    strcat(many, "0]}");
    CHECK(xiaotai_cloud_ai_read(many, strlen(many), NULL, 0, &scratch, &m, &packet) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(!packet.word && !packet.size && !m.kind);
    CHECK(xiaotai_cloud_ai_read("{}", 2, NULL, 0, NULL, &m, &packet) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_cloud_ai_read("[]", 2, NULL, 0, &scratch, &m, &packet) == XIAOTAI_ERR_INVALID_RESPONSE);
    char huge[1024];
    memset(huge, 'z', sizeof huge - 1);
    huge[sizeof huge - 1] = 0;
    CHECK(xiaotai_cloud_ai_start("id", huge, "", 0, &packet) == XIAOTAI_ERR_INVALID_SIZE && !packet.size);
    CHECK(xiaotai_cloud_ai_start("", "dev", "", 0, &packet) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_json_token_t tokens[64];
    xiaotai_json_doc_t doc;
    size_t count = 0;

    char oversized[1400];
    snprintf(oversized, sizeof oversized, "{\"id\":\"1\",\"result\":{\"session_id\":\"%s\","
             "\"input_audio\":{\"codec\":\"alaw\",\"sample_rate\":8000,\"channels\":1},"
             "\"output_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1}}}", huge);
    CHECK(!xiaotai_cloud_ai_read(oversized, strlen(oversized), "1", 0, &scratch, &m, &packet));
    CHECK(m.kind == XIAOTAI_CLOUD_AI_ACCEPTED && !packet.size && !packet.word);
    for (size_t i = 0; i < XIAOTAI_CLOUD_AI_REQUEST_MAX; ++i) CHECK(!((unsigned char *)&scratch)[i]);

    static const char ACCEPT[] =
        " {\"jsonrpc\":\"2.0\",\"id\":\"00000000deadbeef\",\"result\":{\"session_id\":\"s-1\","
        "\"input_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1},"
        "\"output_audio\":{\"codec\":\"alaw\",\"sample_rate\":8000,\"channels\":1}}}\n";
    read_text(ACCEPT, "00000000deadbeef");
    CHECK(m.kind == XIAOTAI_CLOUD_AI_ACCEPTED);
    read_text(ACCEPT, "0000000000000001");
    CHECK(m.kind == XIAOTAI_CLOUD_AI_OTHER_REPLY);
    read_text("{\"id\":\"1\",\"error\":{\"code\":-1}}", "1");
    CHECK(m.kind == XIAOTAI_CLOUD_AI_REFUSED);
    read_text("{\"id\":\"1\",\"result\":{\"session_id\":\"s\",\"input_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,"
              "\"channels\":1},\"output_audio\":{\"codec\":\"g711a\",\"sample_rate\":8000,\"channels\":1}}}",
              "1");
    CHECK(m.kind == XIAOTAI_CLOUD_AI_UNSUPPORTED);
    read_text("{\"id\":\"1\",\"result\":{}}", "1");
    CHECK(m.kind == XIAOTAI_CLOUD_AI_UNSUPPORTED);

    read_text("{\"jsonrpc\":\"2.0\",\"method\":\"caption\",\"params\":{\"caption_type\":1,\"text\":\"\\u4f60\\u597d\","
              "\"is_final\":true,\"emotion\":\"happy\",\"mode\":0}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_CAPTION && m.u.caption.from_ai && m.u.caption.final && !m.u.caption.pieces);
    CHECK(!strcmp(m.u.caption.text, "\xe4\xbd\xa0\xe5\xa5\xbd") && !strcmp(m.u.caption.emotion, "happy") && !m.u.caption.truncated);
    read_text("{\"method\":\"caption\",\"params\":{\"caption_type\":0,\"text\":\"hello\",\"is_final\":false,\"mode\":1}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_CAPTION && !m.u.caption.from_ai && !m.u.caption.final && m.u.caption.pieces && !strcmp(m.u.caption.text, "hello"));
    read_text("{\"method\":\"caption\",\"params\":{\"text\":\"no type\"}}", NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_INVALID);
    static char longer[XIAOTAI_CLOUD_AI_TEXT_MAX + 80U];
    int at = snprintf(longer, sizeof longer, "{\"method\":\"caption\",\"params\":{\"caption_type\":1,\"text\":\"");
    memset(longer + at, 'a', XIAOTAI_CLOUD_AI_TEXT_MAX);
    strcpy(longer + at + XIAOTAI_CLOUD_AI_TEXT_MAX, "\"}}");
    read_text(longer, NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_CAPTION && m.u.caption.truncated && !m.u.caption.text[0]);

    read_text("{\"method\":\"round_start\"}", NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_ROUND_START);
    read_text("{\"method\":\"round_end\"}", NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_ROUND_END);
    read_text("{\"method\":\"interrupt\"}", NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_INTERRUPT);
    read_text("{\"method\":\"end_session\"}", NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_END);
    read_text("{\"method\":\"device_action\",\"params\":{}}", NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_UNKNOWN && !m.u.method.reply_required);
    read_text("[1,2]", NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_INVALID);
    read_text("{\"method\":", NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_INVALID);

    /* Tool call: device_action calling WeChat contact (int id, audio). */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_contact\",\"arguments\":{"
              "\"contact_name\":\"爸爸\",\"channel\":\"wechat\",\"call_type\":\"audio\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT);
    CHECK(m.u.method.reply_required && m.u.method.id_kind == XIAOTAI_CLOUD_AI_ID_INT && m.u.method.id_int == 7);
    CHECK(m.u.method.channel == XIAOTAI_CLOUD_AI_CHANNEL_WECHAT && m.u.method.media == XIAOTAI_CLOUD_AI_MEDIA_AUDIO);
    CHECK(!strcmp(m.u.method.target_name, "爸爸") && !m.u.method.target_id[0]);

    char *reply = (char *)packet.payload;
    CHECK(xiaotai_cloud_ai_tool_reply(&m, true, 0, "ok", "正在呼叫爸爸", XIAOTAI_CLOUD_AI_CHANNEL_WECHAT, NULL,
                                     "爸爸", &packet) == XIAOTAI_OK);
    CHECK(packet.size == strlen(reply));
    CHECK(xiaotai_json_parse(reply, packet.size, tokens, 64, &count, &doc) == XIAOTAI_OK);
    int64_t rid = 0;
    bool rok = false;
    CHECK(xiaotai_json_int(&doc, xiaotai_json_get(&doc, 0, "id"), &rid) == XIAOTAI_OK && rid == 7);
    CHECK(xiaotai_json_bool(&doc, xiaotai_json_find(&doc, 0, "result.ok"), &rok) == XIAOTAI_OK && rok);
    CHECK(xiaotai_json_equals(&doc, xiaotai_json_find(&doc, 0, "result.contact_type"), "wechat_voip"));
    CHECK(xiaotai_json_equals(&doc, xiaotai_json_find(&doc, 0, "result.matched_name"), "爸爸"));
    CHECK(xiaotai_cloud_ai_tool_reply(&m, true, 0, "ok", "ok", 3, NULL, NULL, &packet) ==
          XIAOTAI_ERR_INVALID_ARG && !packet.size);
    CHECK(xiaotai_cloud_ai_tool_reply(&m, true, 0, "ok", huge, 0, NULL, NULL, &packet) ==
          XIAOTAI_ERR_INVALID_SIZE && !reply[0]);

    /* Tool call: call_wechat action defaults channel to WeChat, omitted media to DEFAULT. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"tool-wx\",\"method\":\"device_action\","
              "\"params\":{\"action\":\"call_wechat\",\"data\":{\"target\":\"  妈妈  \"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT);
    CHECK(m.u.method.reply_required && m.u.method.id_kind == XIAOTAI_CLOUD_AI_ID_STRING && !strcmp(m.u.method.id_str, "tool-wx"));
    CHECK(m.u.method.channel == XIAOTAI_CLOUD_AI_CHANNEL_WECHAT && m.u.method.media == XIAOTAI_CLOUD_AI_MEDIA_DEFAULT);
    CHECK(!strcmp(m.u.method.target_name, "妈妈"));

    /* Tool call: MCP tools/call calling device contact with video and target_id. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"mcp-1\",\"method\":\"tools/call\","
              "\"params\":{\"name\":\"call_device\",\"arguments\":{"
              "\"name\":\"客厅\",\"target_id\":\"dev-1\",\"channel\":\"device\",\"media\":\"video\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT);
    CHECK(m.u.method.channel == XIAOTAI_CLOUD_AI_CHANNEL_DEVICE && m.u.method.media == XIAOTAI_CLOUD_AI_MEDIA_VIDEO);
    CHECK(!strcmp(m.u.method.target_name, "客厅") && !strcmp(m.u.method.target_id, "dev-1"));

    /* params.name ("call_contact") must NOT bleed into target_name when arguments has no contact. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"no-target\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_contact\",\"arguments\":{}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_INVALID);

    /* Legacy call_intent notification has reply_required == false. */
    read_text("{\"jsonrpc\":\"2.0\",\"method\":\"call_intent\",\"params\":{\"contact_name\":\"客厅\"}}", NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT);
    CHECK(!m.u.method.reply_required && m.u.method.id_kind == XIAOTAI_CLOUD_AI_ID_NONE && !strcmp(m.u.method.target_name, "客厅"));
    CHECK(xiaotai_cloud_ai_tool_reply(&m, true, 0, "ok", "ok", 0, NULL, NULL, &packet) ==
          XIAOTAI_ERR_INVALID_ARG);

    /* Tool call: join_room / room_join_by_code with leading zeros, with and without password. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"rm-1\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"room_join_by_code\",\"arguments\":{\"room_code\":\"007123\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM);
    CHECK(m.u.method.reply_required && !strcmp(m.u.method.room_code, "007123") && !m.u.method.room_password[0]);

    read_text("{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/call\","
              "\"params\":{\"name\":\"join_room\",\"arguments\":{\"room_code\":\"631578\",\"password\":\"0429\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM);
    CHECK(m.u.method.id_kind == XIAOTAI_CLOUD_AI_ID_INT && m.u.method.id_int == 9);
    CHECK(!strcmp(m.u.method.room_code, "631578") && !strcmp(m.u.method.room_password, "0429"));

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
        CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_INVALID);
    }

    /* Policy-sensitive names are ordinary actions at the wire boundary. */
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
        CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION && m.u.method.reply_required);
        CHECK(m.u.method.action_count == 1U && !strcmp(m.u.method.actions[0], forbidden_actions[i]));
        snprintf(buf, sizeof buf, "{\"jsonrpc\":\"2.0\",\"id\":\"d-%zu\",\"method\":\"%s\",\"params\":{}}",
                 i, forbidden_actions[i]);
        read_text(buf, NULL);
        CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION && m.u.method.reply_required);
        CHECK(m.u.method.action_count == 1U && !strcmp(m.u.method.actions[0], forbidden_actions[i]));
    }
    CHECK(xiaotai_cloud_ai_tool_reply(&m, false, -32003, "forbidden", "不允许语音挂断",
                                     0, NULL, NULL, &packet) == XIAOTAI_OK);
    CHECK(xiaotai_json_parse(reply, packet.size, tokens, 64, &count, &doc) == XIAOTAI_OK);
    int64_t ecode = 0;
    bool eok = true;
    CHECK(xiaotai_json_int(&doc, xiaotai_json_find(&doc, 0, "error.code"), &ecode) == XIAOTAI_OK && ecode == -32003);
    CHECK(xiaotai_json_bool(&doc, xiaotai_json_find(&doc, 0, "error.data.ok"), &eok) == XIAOTAI_OK && !eok);
    CHECK(xiaotai_json_equals(&doc, xiaotai_json_find(&doc, 0, "error.data.status"), "forbidden"));

    /* Keep the original params slice verbatim, even for nested product tools. */
    static const char custom[] = "{\"id\":8,\"method\":\"tools/call\",\"params\": "
                                 "{ \"name\":\"lock_relay\", \"arguments\":{\"pins\":[3,1],\"on\":true} } }";
    read_text(custom, NULL);
    CHECK(m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION && m.u.method.reply_required);
    CHECK(m.u.method.action_count == 1U && !strcmp(m.u.method.actions[0], "lock_relay"));
    CHECK(m.u.method.raw_params_json == strstr(custom, "{ \"name\""));
    CHECK(m.u.method.raw_params_size == strlen(m.u.method.raw_params_json) - 2U);

    read_text("{\"method\":\"hangup\",\"params\":{\"why\":\"remote\"}}", NULL);
    CHECK(m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION && !m.u.method.reply_required);
    CHECK(!strcmp(m.u.method.actions[0], "hangup"));
    CHECK(m.u.method.raw_params_size == strlen("{\"why\":\"remote\"}") &&
          !memcmp(m.u.method.raw_params_json, "{\"why\":\"remote\"}", m.u.method.raw_params_size));

    read_text("{\"method\":\"lock_relay\"}", NULL);
    CHECK(m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION && !m.u.method.raw_params_json &&
          !m.u.method.raw_params_size && !strcmp(m.u.method.actions[0], "lock_relay"));
    read_text("{\"method\":\"device_action\",\"params\":{\"data\":{\"tool\":\" LoCk_Relay \"}}}", NULL);
    CHECK(m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION && !strcmp(m.u.method.actions[0], "LoCk_Relay"));

    /* Never silently truncate a tool into a different valid action. */
    snprintf(oversized, sizeof oversized, "{\"method\":\"tools/call\",\"params\":{\"name\":\"%0*d\"}}",
             (int)XIAOTAI_CLOUD_AI_ACTION_MAX, 1);
    read_text(oversized, NULL);
    CHECK(m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_UNKNOWN && !m.u.method.action_count);
    snprintf(oversized, sizeof oversized, "{\"method\":\"tools/call\",\"params\":{\"name\":\"call_contact\","
             "\"arguments\":{\"contact_name\":\"客厅\",\"tool\":\"hangup_%0*d\"}}}",
             (int)XIAOTAI_CLOUD_AI_ACTION_MAX, 1);
    read_text(oversized, NULL);
    CHECK(m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_UNKNOWN);
    read_text("{\"method\":\" call_contact \",\"params\":{\"contact_name\":\"客厅\"}}", NULL);
    CHECK(m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION); /* never promote a padded method to a call */
    read_text("{\"method\":\"device_action\",\"params\":{\"action\":false,\"tool\":\"call_contact\","
              "\"contact_name\":\"客厅\"}}", NULL);
    CHECK(m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_UNKNOWN);

    /* Other product actions also reach the caller. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"u1\",\"method\":\"device_action\",\"params\":{\"name\":\"dance\"}}", NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION && m.u.method.reply_required);
    CHECK(!strcmp(m.u.method.actions[0], "dance"));

    /* P1: call_device strictly restricts to DEVICE channel; conflicting channel rejected. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"cd-1\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_device\",\"arguments\":{\"contact_name\":\"客厅\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT &&
          m.u.method.channel == XIAOTAI_CLOUD_AI_CHANNEL_DEVICE);
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"cd-bad\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_device\",\"arguments\":{\"contact_name\":\"妈妈\",\"channel\":\"wechat\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_INVALID);
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"cw-bad\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_wechat\",\"arguments\":{\"contact_name\":\"客厅\",\"channel\":\"device\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_INVALID);

    /* Structured calls retain alternate selectors for the product policy. */
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"fb-1\",\"method\":\"device_action\","
              "\"params\":{\"action\":\"call_contact\",\"name\":\"hangup\",\"arguments\":{\"contact_name\":\"客厅\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT);
    CHECK(m.u.method.action_count == 2U && !strcmp(m.u.method.actions[0], "call_contact") &&
          !strcmp(m.u.method.actions[1], "hangup"));
    read_text("{\"jsonrpc\":\"2.0\",\"id\":\"fb-2\",\"method\":\"device_action\","
              "\"params\":{\"name\":\"call_contact\",\"arguments\":{\"action\":\"leave_room\",\"contact_name\":\"客厅\"}}}",
              NULL);
    CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT);
    CHECK(m.u.method.action_count == 2U && !strcmp(m.u.method.actions[1], "leave_room"));
    read_text("{\"method\":\"tools/call\",\"params\":{\"action\":\"one\",\"name\":\"two\","
              "\"tool\":\"three\",\"function\":\"four\",\"args\":{\"action\":\"five\","
              "\"tool\":\"six\",\"function\":\"seven\"}}}", NULL);
    CHECK(m.u.method.action_count == 7U && !strcmp(m.u.method.actions[0], "one") &&
          !strcmp(m.u.method.actions[6], "seven"));

    /* Prefix variants are passed through without normalization. */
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
        CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION && m.u.method.reply_required);
        CHECK(m.u.method.action_count == 1U && !strcmp(m.u.method.actions[0], forbidden_variants[i]));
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
        CHECK(m.kind == XIAOTAI_CLOUD_AI_METHOD && m.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_INVALID && !m.u.method.reply_required);
    }

    printf("net_cloud_ai_wire: all checks passed\n");
    return 0;
}
