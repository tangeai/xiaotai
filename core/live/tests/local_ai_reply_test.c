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

static unsigned polls;
static xiaotai_media_status_t pending_audio(uint64_t rtc, bool finish, bool *drained, uint64_t *completed)
{
    assert(rtc == reply.generation && finish);
    *drained = false;
    *completed = 0;
    ++polls;
    return XIAOTAI_MEDIA_BUSY;
}

static void check_remote_end(void)
{
    xiaotai_cloud_ai_packet end;
    assert(xiaotai_cloud_ai_end(&end) == XIAOTAI_OK);
    xiaotai_cloud_service_rtc_command_event event = {
        .generation = reply.generation - 1, .word = end.word, .size = end.size,
    };
    assert(end.size <= sizeof event.data);
    memcpy(event.data, end.payload, end.size);
    /* The replay has no pump worker to acknowledge the decoded handshake. */
    live_lock_acquire();
    const ai_phase_t phase = g_live.ai.phase;
    assert(ai_step(&g_live.ai.phase, AI_ACCEPT));
    g_live.has_custom_media = true;
    g_live_variant.media_ops.progress = pending_audio;
    live_lock_release();
    receive(&event);
    assert(!polls && !g_live.ai.drain_deadline);
    event.generation = reply.generation;
    receive(&event);
    const int64_t deadline = g_live.ai.drain_deadline;
    assert(polls == 1 && deadline > xiaotai_time_us());
    receive(&event);
    assert(polls == 2 && g_live.ai.drain_deadline == deadline);
    live_lock_acquire();
    assert(live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    g_live.ai.drain_deadline = 0;
    g_live_variant.media_ops.progress = NULL;
    g_live.has_custom_media = false;
    g_live.ai.phase = phase;
    live_lock_release();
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
    assert(ai_step(&g_live.ai.phase, AI_SEND));
    strcpy(g_live.ai.request_id, "1234");
    reply.size = (uint16_t)strlen((const char *)reply.data);
    receive(&reply);
    assert(g_live.ai.interrupt.size > 0);
#ifdef MEASURE_AI_REPLY
    /* Warm up lazy bindings first. Measure the complete second decode,
     * including the dispatch wrapper, JSON parser and interrupt builder. */
    g_live.ai.interrupt.size = 0;
    size_t used = 0;
    assert(xiaotai_host_stack_measure(receive, &reply, &used));
    fprintf(stderr, "AI reply stack: %zu bytes\n", used);
    assert(used && used <= XIAOTAI_FRAMEWORK_HANDLER_STACK_BYTES);
    assert(g_live.ai.interrupt.size > 0);
#endif
    check_remote_end();
    live_lock_acquire();
    live_ai_io_op_t op = {.kind = LIVE_AI_IO_SEND_CMD, .biz_gen = live_snap_locked()->ai.generation,
        .rtc_gen = reply.generation, .packet.word = reply.word, .cops.rtc_send_command = reject};
    live_lock_release();
    memcpy(op.packet.payload, "{}", 2);
    op.packet.size = 2;
    live_sess_ai_exec_io_op(&op);
    assert(attempts == 1 && g_live.ai.failure == AI_FAIL_NONE);
    op.kind = LIVE_AI_IO_INTERRUPT;
    op.packet = g_live.ai.interrupt;
    assert(op.packet.size <= sizeof op.packet.payload && op.packet.word == reply.word);
    live_sess_ai_exec_io_op(&op);
    assert(attempts == 2 && g_live.ai.failure == AI_FAIL_STOP_RTC);
    assert(g_live.ai.fail_biz_gen == 17 && g_live.ai.fail_rtc_gen == reply.generation);
    assert(!strcmp(g_live.ai.fail_stage, "interrupt_send"));
    return 0;
}
