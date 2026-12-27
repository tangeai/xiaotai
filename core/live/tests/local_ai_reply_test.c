// SPDX-License-Identifier: MIT
/* Replay the handshake on a live generation without opening a transport. */
#include "live_session_internal.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#ifdef MEASURE_AI_REPLY
#include "host_stack.h"
#endif

static xiaotai_cloud_service_rtc_command_event reply = {
    .generation = 53, .word = 0x2100,
    .data = "{\"id\":\"1234\",\"result\":{\"session_id\":\"test\\\"token\","
            "\"input_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1},"
            "\"output_audio\":{\"codec\":\"opus\",\"sample_rate\":16000,\"channels\":1}}}"
};
static void receive(void *event)
{
    live_sess_ai_on_rtc_command(event);
}

static unsigned attempts;
static xiaotai_err_t reject(xiaotai_cloud_service_session *cs, uint64_t generation, uint32_t word,
                             const uint8_t *data, size_t size)
{
    (void)cs;
    assert(generation == reply.generation && word == reply.word);
    assert(size && data[0] == '{');
    ++attempts;
    return XIAOTAI_FAIL;
}

int main(void)
{
    g_live.registered = true;
    live_lock_acquire();
    live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
    live_view_set_ai_generation_locked(17);
    live_lock_release();
    g_live.fg_rtc_gen = reply.generation;
    g_live.ai_handshake_sent = true;
    strcpy(g_live.ai_request_id, "1234");
    reply.size = (uint16_t)strlen((const char *)reply.data);
    receive(&reply);
    assert(g_live.ai_interrupt_size > 0);
#ifdef MEASURE_AI_REPLY
    /* Warm up lazy bindings first. Measure the complete second decode,
     * including the dispatch wrapper, JSON parser and interrupt builder. */
    g_live.ai_interrupt_size = 0;
    size_t used = 0;
    assert(xiaotai_host_stack_measure(receive, &reply, &used));
    fprintf(stderr, "AI reply stack: %zu bytes\n", used);
    assert(used && used <= XIAOTAI_FRAMEWORK_HANDLER_STACK_BYTES);
    assert(g_live.ai_interrupt_size > 0);
#endif
    live_lock_acquire();
    live_ai_io_op_t op = {.kind = LIVE_AI_IO_SEND_CMD, .biz_gen = live_snap_locked()->ai.generation,
        .rtc_gen = reply.generation, .word = reply.word, .cops.rtc_send_command = reject};
    live_lock_release();
    memcpy(op.payload, "{}", 2);
    op.payload_len = 2;
    live_sess_ai_exec_io_op(&op);
    assert(attempts == 1 && !g_live.ai_fail_pending);
    op.interrupt = true;
    op.payload_len = g_live.ai_interrupt_size;
    assert(op.payload_len <= sizeof(op.payload));
    live_lock_release();
    memcpy(op.payload, g_live.ai_interrupt_packet, op.payload_len);
    live_sess_ai_exec_io_op(&op);
    assert(attempts == 2 && g_live.ai_fail_pending && g_live.ai_fail_stop_rtc);
    assert(g_live.ai_fail_biz_gen == 17 && g_live.ai_fail_rtc_gen == reply.generation);
    assert(!strcmp(g_live.ai_fail_stage, "interrupt_send"));
    return 0;
}
