// SPDX-License-Identifier: MIT
#include "xiaotai/desk.h"

#include "desk_internal.h"
#include "xiaotai/call.h"
#include "xiaotai/rtc_loopback.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* The network engine's event names (xiaotai/net.h), matched by name only. */
#define NET_UP "net.up"
#define NET_DOWN "net.down"

static uint32_t s_ai;
/* Owner task only: the link as said last, and the generation of its address. */
static bool s_network_up;
static int32_t s_generation;
static xiaotai_desk_say_fn s_say;
static void *s_say_ctx;
static xiaotai_rtc_loopback_t s_loopback;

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

/* The call itself is the call module's (xiaotai/call.h); the desk asks and
 * says what happened. */
static void ring(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    uint32_t session;
    if (xiaotai_call_announce(XIAOTAI_DESK_PEER, NULL, &session) == XIAOTAI_ERR_BUSY)
        say("已有通话，第二路来电回忙音");
}

static void answer(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    const xiaotai_err_t err = xiaotai_call_accept(0);
    if (err == XIAOTAI_ERR_INVALID_STATE) say("没有来电可接");
    else if (err != XIAOTAI_OK) say("设备忙，接不了来电");
}

static void reject(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    if (xiaotai_call_reject(0) != XIAOTAI_OK) say("没有来电可拒");
}

static void hangup(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    if (xiaotai_call_hangup(0) != XIAOTAI_OK) say("没有通话");
}

static void call_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    const char *name = event->name;
    if (!strcmp(name, XIAOTAI_EVENT_CALL_RINGING)) {
        say("来电响铃");
    } else if (!strcmp(name, XIAOTAI_EVENT_CALL_WAITING)) {
        say("AI 对话中有来电，已转为来电提醒（AI 继续）");
    } else if (!strcmp(name, XIAOTAI_EVENT_CALL_CONNECTED)) {
        say("已接听，通话中");
    } else if (!strcmp(name, XIAOTAI_EVENT_CALL_ENDED)) {
        const char *why = event->args.text;
        if (!strcmp(why, "local")) say("已挂断，设备空闲");
        else if (!strcmp(why, "missed")) say("响铃超时，来电自动结束");
        else if (!strcmp(why, "rejected")) say(s_ai ? "已拒接来电，AI 对话继续" : "已拒接来电");
        else {
            char text[96];
            snprintf(text, sizeof text, "通话结束（%s）", why);
            say(text);
        }
    }
}

static void network_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!strcmp(event->name, NET_UP)) {
        /* The same address again (its station address became known): said once. */
        if (s_network_up && event->args.value == s_generation) return;
        s_network_up = true;
        s_generation = event->args.value;
        char text[64];
        snprintf(text, sizeof text, "网络已连上（第 %ld 个地址）", (long)event->args.value);
        say(text);
    } else if (s_network_up) {
        s_network_up = false;
        say("网络已断开");
    }
}

static xiaotai_err_t desk_init(void)
{
    s_ai = 0;
    s_network_up = false;
    s_generation = 0;
    xiaotai_err_t err;
    if ((err = desk_status_init()) != XIAOTAI_OK) return err;
    if ((err = xiaotai_event_subscribe(NET_UP, network_event, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_event_subscribe(NET_DOWN, network_event, NULL)) != XIAOTAI_OK) return err;
    static const char *const calls[] = {XIAOTAI_EVENT_CALL_RINGING, XIAOTAI_EVENT_CALL_WAITING,
                                        XIAOTAI_EVENT_CALL_CONNECTED, XIAOTAI_EVENT_CALL_ENDED};
    for (size_t i = 0; i < sizeof calls / sizeof calls[0]; ++i)
        if ((err = xiaotai_event_subscribe(calls[i], call_event, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.ai", ai, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.ring", ring, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.answer", answer, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.reject", reject, NULL)) != XIAOTAI_OK) return err;
    return xiaotai_intent_handle("desk.hangup", hangup, NULL);
}

xiaotai_err_t xiaotai_desk_use_loopback(void)
{
    const xiaotai_call_config_t config = {
        .backend = xiaotai_rtc_loopback(&s_loopback),
        .device_id = "desk",
        .ring_timeout_ms = XIAOTAI_DESK_RING_MS,
    };
    return xiaotai_call_configure(&config);
}

const xiaotai_module_t *xiaotai_desk_module(xiaotai_desk_say_fn say_fn, void *ctx)
{
    static const xiaotai_priority_t ranks[] = {{"ai", 1}, {0}};
    static const char *const depends[] = {"call", NULL};
    static const xiaotai_module_t desk = {
        .name = "desk", .depends = depends, .init = desk_init, .activities = ranks};
    s_say = say_fn;
    s_say_ctx = ctx;
    return &desk;
}
