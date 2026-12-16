// SPDX-License-Identifier: MIT
#include "xiaotai/desk.h"

#include <stddef.h>

static uint32_t s_ai, s_call, s_timer;
static bool s_ringing;
static xiaotai_desk_say_fn s_say;
static void *s_say_ctx;

static void say(const char *text)
{
    if (s_say) s_say(text, s_say_ctx);
}

static void revoked(uint32_t id, xiaotai_revoke_t why, void *ctx)
{
    (void)why;
    (void)ctx;
    if (id == s_ai) {
        s_ai = 0;
        say("AI 对话被来电打断，已收回麦克风");
    }
}

static void ai(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    static const xiaotai_activity_t activity = {
        .name = "ai", .resources = XIAOTAI_RESOURCE_AUDIO_IN, .revoked = revoked};
    if (s_ai) {
        say("AI 已经在听");
        return;
    }
    say(xiaotai_activity_begin(&activity, &s_ai) == XIAOTAI_OK ? "AI 开始听你说"
                                                                : "通话占着设备，AI 进不来（BUSY）");
}

static void end_call(const char *text)
{
    if (s_timer) xiaotai_timer_cancel(s_timer);
    s_timer = 0;
    if (s_call) xiaotai_activity_end(s_call);
    s_call = 0;
    s_ringing = false;
    say(text);
}

static void ring_timeout(void *ctx)
{
    (void)ctx;
    s_timer = 0;
    if (s_ringing) end_call("响铃超时，来电自动结束");
}

static void ring(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    static const xiaotai_activity_t activity = {
        .name = "call", .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT, .revoked = revoked};
    if (xiaotai_activity_begin(&activity, &s_call) != XIAOTAI_OK) {
        say("已有通话，第二路来电回忙音");
        return;
    }
    s_ringing = true;
    (void)xiaotai_timer_start(XIAOTAI_DESK_RING_MS, ring_timeout, NULL, &s_timer);
    say("来电响铃");
}

static void answer(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    if (!s_ringing) {
        say("没有来电可接");
        return;
    }
    xiaotai_timer_cancel(s_timer);
    s_timer = 0;
    s_ringing = false;
    say("已接听，通话中");
}

static void hangup(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    if (s_call) end_call("已挂断，设备空闲");
    else say("没有通话");
}

static xiaotai_err_t desk_init(void)
{
    s_ai = s_call = s_timer = 0;
    s_ringing = false;
    xiaotai_err_t err;
    if ((err = xiaotai_intent_handle("desk.ai", ai, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.ring", ring, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.answer", answer, NULL)) != XIAOTAI_OK) return err;
    return xiaotai_intent_handle("desk.hangup", hangup, NULL);
}

const xiaotai_module_t *xiaotai_desk_module(xiaotai_desk_say_fn say_fn, void *ctx)
{
    static const xiaotai_priority_t ranks[] = {{"ai", 1}, {"call", 3}, {0}};
    static const xiaotai_module_t desk = {.name = "desk", .init = desk_init, .activities = ranks};
    s_say = say_fn;
    s_say_ctx = ctx;
    return &desk;
}
