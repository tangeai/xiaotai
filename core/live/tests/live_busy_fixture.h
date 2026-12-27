// SPDX-License-Identifier: MIT
#pragma once

/* The platform session takes one business request at a time. While a background
 * refresh holds it, one chosen step below answers BUSY `busy_left` times. */
enum busy_flow { BUSY_AI, BUSY_CALL, BUSY_ROOM };
enum busy_step {
    BUSY_NONE, BUSY_ACCESS, BUSY_ROLE, BUSY_RTC_START, BUSY_CONNECT,
    BUSY_SUBSCRIBE, BUSY_COMMAND, BUSY_PUMP, BUSY_MEMBERS,
};
enum busy_end { BUSY_END_USER, BUSY_END_OFFLINE, BUSY_END_NEW_ONLINE, BUSY_END_RESET };
#define BUSY_FOREVER 1000000U
static atomic_uint busy_step, busy_left, busy_hits, busy_infos;
static atomic_int busy_then; /* what the step answers once the platform is free */

static void busy_arm(enum busy_step step, unsigned times, xiaotai_err_t then)
{
    atomic_store(&busy_step, BUSY_NONE);
    atomic_store(&busy_left, times);
    atomic_store(&busy_hits, 0U);
    atomic_store(&busy_infos, 0U);
    atomic_store(&busy_then, (int)then);
    atomic_store(&busy_step, step);
}

static xiaotai_err_t busy_at(enum busy_step step)
{
    if (atomic_load(&busy_step) != step) return XIAOTAI_OK;
    if (atomic_load(&busy_left) == 0U) return (xiaotai_err_t)atomic_load(&busy_then);
    atomic_fetch_sub(&busy_left, 1U);
    atomic_fetch_add(&busy_hits, 1U);
    return XIAOTAI_ERR_BUSY;
}

static xiaotai_err_t busy_ai_access(xiaotai_cloud_service_session *s, xiaotai_cloud_service_access *out)
{
    const xiaotai_err_t e = busy_at(BUSY_ACCESS);
    return e ? e : fc_ai_access(s, out);
}

static xiaotai_err_t busy_ai_role(xiaotai_cloud_service_session *s, xiaotai_cloud_service_access_ref ref,
                                  char *out, size_t cap)
{
    const xiaotai_err_t e = busy_at(BUSY_ROLE);
    return e ? e : fc_ai_role_id(s, ref, out, cap);
}

static xiaotai_err_t busy_call_info(xiaotai_cloud_service_session *s, const char *peer, const char *room,
                                    xiaotai_cloud_service_access *out)
{
    assert(!xiaotai_on_owner());
    const xiaotai_err_t e = busy_at(BUSY_ACCESS);
    posting_info = atomic_load(&block_info_post);
    if (!e) atomic_fetch_add(&busy_infos, 1U);
    return e ? e : fc_call_info(s, peer, room, out);
}

static xiaotai_err_t busy_rtc_start(xiaotai_cloud_service_session *s, xiaotai_cloud_service_rtc_mode mode,
                                    uint64_t rtc)
{
    if (mode == XIAOTAI_CLOUD_SERVICE_RTC_IDLE) return fc_rtc_start(s, mode, rtc);
    xiaotai_err_t e = busy_at(BUSY_RTC_START);
    if (!e) e = fc_rtc_start(s, mode, rtc);
    const xiaotai_cloud_service_rtc_event ready = {.generation = rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY};
    if (!e) assert(xiaotai_live_feed_rtc_event(&ready) == XIAOTAI_OK);
    return e;
}

static xiaotai_err_t busy_rtc_connect(xiaotai_cloud_service_session *s, uint64_t rtc,
                                      xiaotai_cloud_service_access_ref ref)
{
    xiaotai_err_t e = busy_at(BUSY_CONNECT);
    if (!e) e = fc_rtc_connect(s, rtc, ref);
    const xiaotai_cloud_service_rtc_event up = {.generation = rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED};
    if (!e) assert(xiaotai_live_feed_rtc_event(&up) == XIAOTAI_OK);
    return e;
}

static xiaotai_err_t busy_subscribe(xiaotai_cloud_service_session *s, uint64_t rtc, uint8_t stream, bool on)
{
    const xiaotai_err_t e = busy_at(BUSY_SUBSCRIBE);
    return e ? e : fc_rtc_subscribe_audio(s, rtc, stream, on);
}

static xiaotai_err_t busy_command(xiaotai_cloud_service_session *s, uint64_t rtc, uint32_t word,
                                  const uint8_t *data, size_t size)
{
    const xiaotai_err_t e = busy_at(BUSY_COMMAND);
    return e ? e : fc_rtc_send_command(s, rtc, word, data, size);
}

static xiaotai_err_t busy_rtc_send(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_rtc_request *q)
{
    const xiaotai_err_t e = busy_at(BUSY_COMMAND);
    return e ? e : fc_rtc_send(s, q);
}

static xiaotai_err_t busy_member(xiaotai_cloud_service_session *s, uint64_t rtc, uint64_t revision,
                                 uint16_t index, xiaotai_cloud_service_room_member *out)
{
    const xiaotai_err_t e = busy_at(BUSY_MEMBERS);
    return e ? e : read_member(s, rtc, revision, index, out);
}

static xiaotai_err_t busy_pump_start(uint64_t rtc, bool video, void *ctx)
{
    const xiaotai_err_t e = busy_at(BUSY_PUMP);
    return e ? e : fa_pump_start(rtc, video, ctx);
}

static atomic_uint dial_attempts;

static xiaotai_err_t busy_dial(xiaotai_cloud_service_session *s, const char *peer, bool video,
                               char *room, size_t cap)
{
    assert(!xiaotai_on_owner());
    ++dial_attempts;
    const xiaotai_err_t e = busy_at(BUSY_ACCESS);
    return e ? e : fc_call_request(s, peer, video, room, cap);
}

static void busy_boot(void)
{
    static const xiaotai_live_assembly_hooks_t hooks = {
        .net_snapshot = fa_net_snapshot, .pump_start = busy_pump_start, .pump_stop = fa_pump_stop};
    busy_arm(BUSY_NONE, 0U, XIAOTAI_OK);
    boot_env(3000U, 3000U);
    dial_attempts = 0U;
    xiaotai_live_cloud_ops_t ops = k_fake_cloud_ops;
    ops.ai_access = busy_ai_access;
    ops.ai_role_id = busy_ai_role;
    ops.call_info = busy_call_info;
    ops.call_request = busy_dial;
    ops.rtc_start = busy_rtc_start;
    ops.rtc_connect = busy_rtc_connect;
    ops.rtc_subscribe_audio = busy_subscribe;
    ops.rtc_send_command = busy_command;
    ops.rtc_send = busy_rtc_send;
    ops.room_member_read = busy_member;
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)0x1, &ops);
    xiaotai_live_set_assembly(&hooks);
    g_cloud.defer_rtc_connect = true; /* the wrappers above answer for the transport */
    g_cloud.assigned_room = (xiaotai_cloud_service_room){
        .assigned = true, .version = 1, .id = "busy-room", .code = "123456"};
}

/* settle() waits for the worker, which is what a busy step keeps occupied. */
static void busy_post(uint8_t action, uint64_t gen)
{
    const xiaotai_ui_request_t req = make_req(action, gen);
    assert(xiaotai_ui_post(&req) == XIAOTAI_OK);
    assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_settled, 2000U));
}

static void busy_begin(enum busy_flow flow)
{
    if (flow == BUSY_AI) {
        busy_post(XIAOTAI_UI_AI_START, 0U);
    } else if (flow == BUSY_ROOM) {
        busy_post(XIAOTAI_UI_ROOM_JOIN, 0U);
    } else {
        const xiaotai_cloud_service_call_signal ring = {.online_generation = 1U,
            .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, .room_id = "busy-call", .caller_id = "peer"};
        assert(xiaotai_live_feed_call_signal(&ring) == XIAOTAI_OK);
        settle();
        assert(snap_now().call.state == XIAOTAI_UI_CALL_RINGING);
        busy_post(XIAOTAI_UI_ANSWER, snap_now().call.generation);
    }
}

static void busy_end_by_user(enum busy_flow flow)
{
    const xiaotai_ui_snapshot_t s = snap_now();
    if (flow == BUSY_AI) busy_post(XIAOTAI_UI_AI_STOP, s.ai.generation);
    else if (flow == BUSY_ROOM) busy_post(XIAOTAI_UI_ROOM_LEAVE, s.room.generation);
    else busy_post(XIAOTAI_UI_HANGUP, s.call.generation);
}

/* Hold the RTC start past the ring deadline without firing the ring timer first. */
static void test_dial_start_failure(void)
{
    const xiaotai_cloud_service_contact peer = {.source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE, .id = "peer"};
    for (unsigned expired = 0; expired < 2U; ++expired) {
        busy_boot();
        assert(!xiaotai_live_set_contacts(&peer, 1U));
        settle();
        busy_arm(BUSY_RTC_START, expired ? BUSY_FOREVER : 1U, XIAOTAI_FAIL);
        post_owner(XIAOTAI_UI_DIAL, snap_now().contacts_generation);
        for (unsigned i = 0; i < 200 && !busy_hits; ++i) xiaotai_delay_ms(5U);
        assert(busy_hits);
        if (expired) {
            live_lock_acquire();
            g_live.call.answer_deadline_us = xiaotai_time_us() - 1;
            live_lock_release();
        }
        assert(wait_until(call_idle, 1000U));
        settle();
        assert(snap_now().call.end_reason == (expired ? XIAOTAI_UI_ANSWER_TIMEOUT : XIAOTAI_UI_CLOUD_FAILED));
        assert(dial_attempts == 1U && g_cloud.call_cancel_calls == 1U && !g_cloud.call_hangup_calls);
    }
}
