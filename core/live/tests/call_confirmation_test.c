// SPDX-License-Identifier: MIT
/* Replay both delivery orders through the RTC owner and subscription worker. */
#include "live_session_internal.h"
#undef NDEBUG
#include <assert.h>

static live_ai_io_op_t pending;
static unsigned queued, subscriptions;
static void (*completion)(void *);
static void *argument;

xiaotai_err_t __wrap_live_sess_enqueue_ai_io(const live_ai_io_op_t *op)
{
    assert(op->kind == LIVE_CALL_SUBSCRIBE && op->wechat);
    live_lock_acquire();
    assert(op->rtc_gen == g_live.call.rtc_gen && op->biz_gen == live_snap_locked()->call.generation);
    live_lock_release();
    pending = *op;
    ++queued;
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_run(void (*fn)(void *), void *ctx)
{
    assert(!completion);
    completion = fn;
    argument = ctx;
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t ms, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    assert(ms == WECHAT_STAGE_MS && fn && ctx);
    *id = 1;
    return XIAOTAI_OK;
}

static xiaotai_err_t subscribe(xiaotai_cloud_service_session *cs, uint64_t rtc, uint8_t stream, bool on)
{
    (void)cs;
    assert(rtc == pending.rtc_gen && !stream && on);
    ++subscriptions;
    return XIAOTAI_OK;
}

static void begin_call(uint64_t rtc)
{
    live_lock_acquire();
    assert(live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE);
    assert(g_live.call.peer == CALL_PEER_WAITING && g_live.call.subscription == CALL_SUB_IDLE);
    const xiaotai_ui_call_t call = {.generation = live_alloc_gen_locked(), .incoming = 1,
        .state = XIAOTAI_UI_CALL_CONNECTING, .previous_released = 1};
    live_view_set_call_locked(&call);
    live_view_set_call_is_wechat_locked(1);
    g_live.call.access = CALL_CONNECT_SUBMITTED;
    g_live.call.rtc_gen = rtc;
    g_live.call.answer_deadline_us = xiaotai_time_us() + 30000000;
    live_lock_release();
}

static void confirm(uint64_t rtc)
{
    const xiaotai_cloud_service_rtc_signal signal = {
        .kind = XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED, .generation = rtc};
    const xiaotai_event_t event = {.data = &signal, .size = sizeof signal};
    live_session_on_rtc_signal(&event, NULL);
}

static void finish_subscription(uint64_t rtc, unsigned count)
{
    confirm(rtc); /* Duplicate while the subscription is pending. */
    assert(queued == count && subscriptions == count - 1);
    live_lock_acquire();
    assert(live_snap_locked()->call.cloud_connected && !live_snap_locked()->call.media_ready);
    assert(live_snap_locked()->call.state == XIAOTAI_UI_CALL_CONNECTING);
    live_lock_release();
    live_sess_call_exec_io_op(&pending);
    assert(subscriptions == count && completion);
    completion(argument);
    completion = NULL;
    live_lock_acquire();
    assert(live_snap_locked()->call.media_ready);
    assert(live_snap_locked()->call.state == XIAOTAI_UI_CALL_TALKING);
    live_lock_release();
    live_session_on_rtc_event(&(xiaotai_cloud_service_rtc_event){
        .generation = rtc, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED});
}

int main(void)
{
    g_live.registered = true;
    g_live.cloud_ops.rtc_subscribe_audio = subscribe;
    begin_call(41);
    confirm(41);
    confirm(41);
    assert(!queued);
    live_session_on_rtc_event(&(xiaotai_cloud_service_rtc_event){
        .generation = 41, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED});
    assert(queued == 1);
    finish_subscription(41, 1);

    /* Hang up after an early confirmation. Do not seed the next call. */
    begin_call(42);
    confirm(42);
    assert(g_live.call.peer == CALL_PEER_CONFIRMED && queued == 1);
    live_session_on_rtc_event(&(xiaotai_cloud_service_rtc_event){
        .generation = 42, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED});
    confirm(42);
    begin_call(43);
    confirm(42);
    live_session_on_rtc_event(&(xiaotai_cloud_service_rtc_event){
        .generation = 43, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED});
    confirm(42);
    assert(queued == 1 && g_live.call.peer == CALL_PEER_WAITING);
    confirm(43);
    finish_subscription(43, 2);
    return 0;
}
