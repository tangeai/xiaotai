// SPDX-License-Identifier: MIT
#include "xiaotai/desk.h"

#include "desk_internal.h"
#include "xiaotai/ai_chat.h"
#include "xiaotai/call.h"
#include "xiaotai/media.h"
#include "xiaotai/rtc_loopback.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* The network engine's event names (xiaotai/net.h), matched by name only. */
#define NET_UP "net.up"
#define NET_DOWN "net.down"

/* Owner task only: the link as said last, and the generation of its address. */
static bool s_network_up;
static int32_t s_generation;
static xiaotai_desk_say_fn s_say;
static void *s_say_ctx;
static xiaotai_rtc_loopback_t s_loopback;
/* Owner task only: the call audio heard back (the call module's audio_out). */
static xiaotai_desk_heard_t s_heard;

/* One period of a 500 Hz tone at 16 kHz, amplitude 8000: a board frame holds
 * exactly ten. */
static const int16_t k_tone[32] = {0,     1561,  3061,  4445,  5657,  6652,  7391,  7846,  8000,  7846,  7391,
                                   6652,  5657,  4445,  3061,  1561,  0,     -1561, -3061, -4445, -5657, -6652,
                                   -7391, -7846, -8000, -7846, -7391, -6652, -5657, -4445, -3061, -1561};

static void say(const char *text)
{
    if (s_say) s_say(text, s_say_ctx);
}

static bool ai_active(void)
{
    xiaotai_ai_chat_status_t chat;
    xiaotai_ai_chat_status(&chat);
    return chat.state == XIAOTAI_AI_CHAT_LISTENING || chat.state == XIAOTAI_AI_CHAT_THINKING ||
           chat.state == XIAOTAI_AI_CHAT_SPEAKING;
}

/* The AI chat is the ai_chat module's (xiaotai/ai_chat.h): "ai" starts it, or
 * resumes it after a call took the audio. */
static void ai(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    xiaotai_ai_chat_status_t chat;
    xiaotai_ai_chat_status(&chat);
    if (ai_active()) {
        say("AI 已经在听");
        return;
    }
    const xiaotai_err_t err =
        chat.state == XIAOTAI_AI_CHAT_PAUSED ? xiaotai_ai_chat_resume() : xiaotai_ai_chat_listen();
    say(err == XIAOTAI_OK ? "AI 开始听你说" : "通话占着设备，AI 进不来（BUSY）");
}

/* Stands in for the AI service: the user's turn ends and the AI answers in
 * two sentences, the first with an emotion; while it already speaks, one more. */
static void speak(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    xiaotai_ai_chat_status_t chat;
    xiaotai_ai_chat_status(&chat);
    if (chat.state == XIAOTAI_AI_CHAT_SPEAKING) {
        (void)xiaotai_ai_chat_say(XIAOTAI_DESK_AI_MORE, NULL);
    } else if (chat.state == XIAOTAI_AI_CHAT_LISTENING && xiaotai_ai_chat_think() == XIAOTAI_OK) {
        (void)xiaotai_ai_chat_say(XIAOTAI_DESK_AI_HELLO, "happy");
        (void)xiaotai_ai_chat_say(XIAOTAI_DESK_AI_HELP, NULL);
    } else {
        say("AI 没在听，说不了话");
    }
}

static void ai_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    char text[XIAOTAI_AI_CHAT_SUBTITLE_MAX + 32];
    if (!strcmp(event->name, XIAOTAI_AI_CHAT_EVENT_SUBTITLE)) {
        snprintf(text, sizeof text, "AI 字幕：%s",
                 event->data && event->size ? (const char *)event->data : event->args.text);
        say(text);
    } else if (!strcmp(event->name, XIAOTAI_AI_CHAT_EVENT_EMOTION)) {
        snprintf(text, sizeof text, "AI 情绪：%s", event->args.text);
        say(text);
    } else if (event->args.value == XIAOTAI_AI_CHAT_PAUSED && !strcmp(event->args.text, "paused:preempted")) {
        say("AI 对话被来电打断，已收回麦克风");
    }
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

static void heard(void *ctx, const int16_t *pcm, size_t samples)
{
    (void)ctx;
    ++s_heard.frames;
    s_heard.samples += samples;
    for (size_t i = 0; i < samples; ++i) s_heard.energy += (uint64_t)((int32_t)pcm[i] * pcm[i]);
}

void xiaotai_desk_heard(xiaotai_desk_heard_t *out)
{
    if (out) *out = s_heard;
}

uint32_t xiaotai_desk_rms(uint64_t energy, uint64_t samples)
{
    if (!samples) return 0;
    /* Integer square root of the mean, bit by bit. */
    uint64_t rest = energy / samples, result = 0, one = 1ULL << 62;
    while (one > rest) one >>= 2;
    while (one) {
        if (rest >= result + one) {
            rest -= result + one;
            result = (result >> 1) + one;
        } else {
            result >>= 1;
        }
        one >>= 2;
    }
    return (uint32_t)result;
}

/* Sends XIAOTAI_DESK_MEDIA_FRAMES frames of the tone through the talking
 * call and says what came back: the loopback returns each PCMA frame at once. */
static void media(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    int16_t frame[XIAOTAI_MEDIA_BOARD_FRAME];
    for (size_t i = 0; i < XIAOTAI_MEDIA_BOARD_FRAME; ++i) frame[i] = k_tone[i % 32U];
    const xiaotai_desk_heard_t before = s_heard;
    unsigned sent = 0, refused = 0;
    for (unsigned i = 0; i < XIAOTAI_DESK_MEDIA_FRAMES; ++i) {
        const xiaotai_err_t err = xiaotai_call_send_audio(frame, XIAOTAI_MEDIA_BOARD_FRAME);
        if (err == XIAOTAI_ERR_INVALID_STATE) {
            say("没有通话在讲，媒体不通");
            return;
        }
        if (err == XIAOTAI_OK) ++sent;
        else ++refused;
    }
    char text[128];
    snprintf(text, sizeof text, "媒体回环 PCMA 8k：发 %u 收 %u/%u 帧，丢 %u，RMS %u", sent,
             (unsigned)(s_heard.frames - before.frames), XIAOTAI_DESK_MEDIA_FRAMES, refused,
             (unsigned)xiaotai_desk_rms(s_heard.energy - before.energy, s_heard.samples - before.samples));
    say(text);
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
        else if (!strcmp(why, "rejected")) say(ai_active() ? "已拒接来电，AI 对话继续" : "已拒接来电");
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
    s_network_up = false;
    s_generation = 0;
    memset(&s_heard, 0, sizeof s_heard);
    xiaotai_err_t err;
    if ((err = desk_status_init()) != XIAOTAI_OK) return err;
    if ((err = xiaotai_event_subscribe(NET_UP, network_event, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_event_subscribe(NET_DOWN, network_event, NULL)) != XIAOTAI_OK) return err;
    static const char *const calls[] = {XIAOTAI_EVENT_CALL_RINGING, XIAOTAI_EVENT_CALL_WAITING,
                                        XIAOTAI_EVENT_CALL_CONNECTED, XIAOTAI_EVENT_CALL_ENDED};
    for (size_t i = 0; i < sizeof calls / sizeof calls[0]; ++i)
        if ((err = xiaotai_event_subscribe(calls[i], call_event, NULL)) != XIAOTAI_OK) return err;
    static const char *const chats[] = {XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_EVENT_SUBTITLE,
                                        XIAOTAI_AI_CHAT_EVENT_EMOTION};
    for (size_t i = 0; i < sizeof chats / sizeof chats[0]; ++i)
        if ((err = xiaotai_event_subscribe(chats[i], ai_event, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.ai", ai, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.speak", speak, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.ring", ring, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.answer", answer, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.reject", reject, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.hangup", hangup, NULL)) != XIAOTAI_OK) return err;
    return xiaotai_intent_handle("desk.media", media, NULL);
}

xiaotai_err_t xiaotai_desk_use_loopback(void)
{
    const xiaotai_call_config_t config = {
        .backend = xiaotai_rtc_loopback(&s_loopback),
        .device_id = "desk",
        .ring_timeout_ms = XIAOTAI_DESK_RING_MS,
        .audio_out = heard,
    };
    return xiaotai_call_configure(&config);
}

const xiaotai_module_t *xiaotai_desk_module(xiaotai_desk_say_fn say_fn, void *ctx)
{
    static const char *const depends[] = {"call", "ai_chat", NULL};
    static const xiaotai_module_t desk = {
        .name = "desk", .depends = depends, .init = desk_init};
    s_say = say_fn;
    s_say_ctx = ctx;
    return &desk;
}
