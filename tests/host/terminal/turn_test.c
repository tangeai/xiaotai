// SPDX-License-Identifier: MIT
/* Exercise the actual wire encoder and transport staging with a
 * synchronous media sink. No microphone or external network. */
#include "ai_interrupt.h"
#include "cloud_turn.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static CloudTurn turn;
static unsigned received;
static uint32_t last_stamp;
static uint8_t expected;
static xiaotai_frame_result_t result;

static xiaotai_frame_result_t accept_packet(uint64_t gen, const xiaotai_media_frame_t *frame)
{
    assert(gen == UINT64_C(0x100000007));
    assert(frame->format == XIAOTAI_FRAME_OPUS_16K);
    assert(frame->timestamp_ms == last_stamp && frame->size == 160);
    for (size_t i = 0; i < frame->size; ++i) assert(frame->data[i] == expected);
    if (result == XIAOTAI_FRAME_OK) ++received;
    return result;
}

static void submit(int64_t now)
{
    turn_submit(&turn, UINT64_C(0x100000007), accept_packet, now, 1, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET);
}

static void packet(uint8_t byte, uint32_t stamp)
{
    uint8_t block[160];
    memset(block, byte, sizeof block);
    xiaotai_media_frame_t f = {.format = XIAOTAI_FRAME_OPUS_16K, .data = block,
                               .size = sizeof block, .timestamp_ms = stamp};
    turn_hold(&turn, &f, 1, XIAOTAI_RTC_AUDIO_OPUS_16K);
    memset(block, 0, sizeof block);
    last_stamp = stamp;
    expected = byte;
}

static bool command(const char *message, bool *fence)
{
    return turn_note(&turn, 0x2100, (const uint8_t *)message, strlen(message), fence);
}

static void reply(void)
{
    static const char response[] =
        "{\"id\":\"1234\",\"result\":{\"session_id\":\"test\\\"token\","
        "\"input_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1},"
        "\"output_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1}}}";
    xiaotai_ai_wire_message_t message;
    xiaotai_ai_wire_read(response, strlen(response), "1234", &message);
    assert(message.kind == XIAOTAI_AI_WIRE_ACCEPTED);
    ai_turn_workspace_t turn = {0};
    ai_wire_read_turn(response, sizeof response, "1234", &message, &turn);
    assert(message.kind == XIAOTAI_AI_WIRE_ACCEPTED);
    size_t n = turn.size;
    uint8_t *data = turn.packet;
    for (size_t i = 0; i < sizeof turn.id; ++i) assert(!turn.id[i]);
    assert(n && n == strlen((const char *)data));
    assert(strstr((char *)data, "\"session_id\":\"test\\\"token\""));
    assert(turn_method(0x2100, data, n) == TURN_CUT);
    assert(turn_method(0x4201, data, n) == TURN_CUT);
    assert(turn_method(0x2200, data, n) == TURN_OTHER);
    xiaotai_json_doc_t doc;
    size_t count = 0;
    assert(!xiaotai_json_parse(response, strlen(response), turn.tokens, XIAOTAI_AI_WIRE_TOKENS, &count, &doc));
    int sid = xiaotai_json_get(&doc, xiaotai_json_get(&doc, 0, "result"), "session_id");
    assert(!ai_wire_interrupt(&doc, sid, turn.id, data, n / 2));
    ai_wire_read_turn(response, strlen(response), "replaced", &message, &turn);
    assert(!turn.size && message.kind == XIAOTAI_AI_WIRE_OTHER_REPLY);
    ai_wire_read_turn("{}", 2, "1234", &message, &turn);
    assert(!turn.size);
    ai_wire_read_turn(response, 1, "1234", &message, &turn);
    assert(!turn.size);
}

int main(void)
{
    reply();
    static const char begin[] = "{\"method\":\"round_start\"}";
    static const char cut[] = "{\"method\":\"interrupt\"}";
    static const char end[] = "{\"method\":\"end_session\"}";
    bool fence;
    packet(3, 27);
    assert(command(begin, &fence) && !fence); /* early greeting before ACK */
    result = XIAOTAI_FRAME_AGAIN;
    submit(10);
    assert(turn.count == 1 && !received);
    result = XIAOTAI_FRAME_OK;
    submit(20000);
    assert(!turn.count && received == 1 && turn.admitted);
    result = XIAOTAI_FRAME_AGAIN;
    packet(4, 28);
    submit(30000);
    assert(!turn.count && turn.drops == 1 && !turn.closed);
    packet(5, 29);
    assert(command(cut, &fence) && !fence && turn.wait_begin && !turn.count && !turn.admitted);
    assert(command(begin, &fence) && fence && !turn.wait_begin);
    turn.offset = TURN_BYTES - 4; /* force a split payload */
    packet(6, 30);
    assert(!command(end, &fence));
    assert(turn.closed && turn.count == 1 && turn.end_size == strlen(end));
    assert(!command(cut, &fence) && turn.count == 1);
    result = XIAOTAI_FRAME_OK;
    submit(40000);
    assert(received == 2 && !turn.count && !memcmp(turn.end_data, end, strlen(end)));
    memset(&turn, 0, sizeof turn);
    for (unsigned i = 0; i <= TURN_PACKETS; ++i) packet(7, 31);
    assert(turn.count == TURN_PACKETS && turn.drops == 1);
    turn_discard(&turn);
    assert(turn.wait_begin && !turn.count && !turn.used);
    assert(command(begin, &fence) && fence);
    packet(8, 32);
    result = XIAOTAI_FRAME_AGAIN;
    submit(1);
    submit(1000001);
    assert(!turn.count && !turn.closed && turn.drops == 2);
    puts("packet greeting, interrupt, burst handoff and terminal drain passed");
}
