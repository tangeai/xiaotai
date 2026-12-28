// SPDX-License-Identifier: MIT
#include "xiaotai/desk.h"

#include "desk_internal.h"
#include "xiaotai/ai_chat.h"
#include "xiaotai/call.h"
#include "xiaotai/intercom.h"
#include "xiaotai/contacts.h"
#include "xiaotai/media.h"
#include "xiaotai/cloud_protocol.h"
#include "../../internal/cloud_sim.h"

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
static cloud_sim s_loopback;
/* Owner task only: the call audio heard back (the call module's audio_out). */
static xiaotai_desk_heard_t s_heard;
static cloud_sim s_room_loopback;
static xiaotai_desk_video_fn s_video_watcher;
static void *s_video_ctx;
static xiaotai_desk_video_key_fn s_video_key_watcher;
static void *s_video_key_ctx;
/* The product's contacts book (glue, before start); read on the owner task. */
static const xiaotai_contacts_t *s_contacts;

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

static bool room_active(void)
{
    xiaotai_intercom_status_t room;
    xiaotai_intercom_status(&room);
    return room.state == XIAOTAI_INTERCOM_LISTENING || room.state == XIAOTAI_INTERCOM_TALKING ||
           room.state == XIAOTAI_INTERCOM_RECEIVING;
}

/* "ai stop": the AI chat ends and gives the audio back. */
static void ai_stop(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    xiaotai_ai_chat_stop();
    say("AI 对话已结束，麦克风已交回");
}

/* ------------------------------------------------------------- intercom */

/* The room is the intercom module's (xiaotai/intercom.h). args.text is the
 * console's words after "room": "join <name>", "leave", "close",
 * "member <id> on|off", "talk <id> on|off", "press", "release". */
/* Cuts the next space-separated word out of *cursor; NULL when none is left. */
static char *next_word(char **cursor)
{
    char *start = *cursor;
    while (*start == ' ') ++start;
    if (!*start) return NULL;
    char *end = start;
    while (*end && *end != ' ') ++end;
    if (*end) *end++ = '\0';
    *cursor = end;
    return start;
}

static void room_command(const xiaotai_args_t *args, void *ctx)
{
    (void)ctx;
    char words[XIAOTAI_ARG_TEXT_MAX];
    snprintf(words, sizeof words, "%s", args ? args->text : "");
    char *cursor = words;
    char *verb = next_word(&cursor);
    char *who = verb ? next_word(&cursor) : NULL;
    char *how = who ? next_word(&cursor) : NULL;
    const bool on = how && !strcmp(how, "on");
    char text[128];
    xiaotai_intercom_status_t before, after;
    xiaotai_intercom_status(&before);
    xiaotai_err_t err = XIAOTAI_ERR_INVALID_ARG;
    if (!verb) {
    } else if (!strcmp(verb, "join") && who) {
        err = xiaotai_intercom_join(who);
        if (err == XIAOTAI_ERR_BUSY)
            say(ai_active() ? "设备忙，进不了对讲（AI 对话占着麦克风）" : "设备忙，进不了对讲（通话占着麦克风）");
        else if (err == XIAOTAI_ERR_INVALID_STATE)
            say("已经在对讲房间里");
        return;
    } else if (!strcmp(verb, "leave") || !strcmp(verb, "close")) {
        err = verb[0] == 'l' ? xiaotai_intercom_leave() : xiaotai_intercom_closed();
        if (err != XIAOTAI_OK) say("不在对讲房间里");
        return;
    } else if (!strcmp(verb, "press")) {
        err = xiaotai_intercom_press();
        if (err == XIAOTAI_ERR_BUSY) {
            snprintf(text, sizeof text, "对讲：%s 正在说话，抢麦失败", before.talker);
            say(text);
        } else if (err != XIAOTAI_OK) {
            say(before.state == XIAOTAI_INTERCOM_SUSPENDED ? "对讲被通话占着，按了不算" : "不在对讲房间里");
        }
        return;
    } else if (!strcmp(verb, "release")) {
        if (xiaotai_intercom_release() != XIAOTAI_OK) say("没在说话");
        return;
    } else if (!strcmp(verb, "member") && who && how) {
        err = xiaotai_intercom_member(who, on);
        xiaotai_intercom_status(&after);
        if (err == XIAOTAI_OK && after.members != before.members) {
            snprintf(text, sizeof text, "对讲：%s %s房间（成员 %u）", who, on ? "进入" : "离开", (unsigned)after.members);
            say(text);
            return;
        }
        if (err == XIAOTAI_ERR_NO_MEM) say("对讲房间满了");
        else if (err != XIAOTAI_OK) say("不在对讲房间里，或成员名不对");
        return;
    } else if (!strcmp(verb, "talk") && who && how) {
        err = xiaotai_intercom_remote_talk(who, on);
        xiaotai_intercom_status(&after);
        if (err == XIAOTAI_OK && after.collisions != before.collisions) {
            if (before.state == XIAOTAI_INTERCOM_TALKING)
                snprintf(text, sizeof text, "对讲：%s 抢麦冲突，话筒还在你手里", who);
            else
                snprintf(text, sizeof text, "对讲：%s 抢麦冲突，%s 还在说", who, before.talker);
            say(text);
        } else if (err == XIAOTAI_ERR_NOT_FOUND) {
            say("对讲：这个人不在房间里");
        } else if (err != XIAOTAI_OK) {
            say("不在对讲房间里");
        }
        return;
    }
    say("对讲命令：room join <名字> | leave | press | release | member <id> on|off | talk <id> on|off");
}

/* Owner task only: the room as said last. */
static uint8_t last_state;
static bool last_by_call;
static char last_talker[XIAOTAI_INTERCOM_MEMBER_MAX];

/* What the room did, said once per change of state or talker. */
static void intercom_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    char text[128];
    if (!strcmp(event->name, XIAOTAI_INTERCOM_EVENT_ENDED)) {
        snprintf(text, sizeof text, "对讲：已离开房间（%s）", event->args.text);
        say(text);
        last_state = XIAOTAI_INTERCOM_IDLE;
        last_by_call = false;
        last_talker[0] = '\0';
        return;
    }
    const uint32_t packed = (uint32_t)event->args.value;
    const uint8_t state = (uint8_t)(packed & 0xffu);
    const bool by_call = (packed >> 16) & 1u;
    if (state == last_state && !strcmp(last_talker, event->args.text)) return;
    const bool resumed = last_state == XIAOTAI_INTERCOM_SUSPENDED && last_by_call;
    last_state = state;
    last_by_call = by_call;
    snprintf(last_talker, sizeof last_talker, "%.*s", (int)(sizeof last_talker - 1U), event->args.text);
    xiaotai_intercom_status_t room;
    xiaotai_intercom_status(&room);
    switch ((xiaotai_intercom_state_t)state) {
    case XIAOTAI_INTERCOM_LISTENING:
        snprintf(text, sizeof text, "%s对讲：在房间 %s 里听（成员 %u）", resumed ? "通话结束，回到" : "", room.room,
                 (unsigned)room.members);
        break;
    case XIAOTAI_INTERCOM_TALKING: snprintf(text, sizeof text, "对讲：你在说话（按住说话）"); break;
    case XIAOTAI_INTERCOM_RECEIVING:
        snprintf(text, sizeof text, "%s对讲：%s 正在说话", resumed ? "通话结束，回到" : "", event->args.text);
        break;
    case XIAOTAI_INTERCOM_SUSPENDED: snprintf(text, sizeof text, "对讲被来电打断，已让出麦克风"); break;
    default: return; /* IDLE: the end says it */
    }
    say(text);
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
    if (xiaotai_call_announce(XIAOTAI_DESK_PEER, &session) == XIAOTAI_ERR_BUSY)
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

/* A whole JPEG (SOI, an APP0 header, EOI), the smallest a camera hands on,
 * and three broken ones: cut at the front, cut at the end, too short. */
static const uint8_t k_jpeg[] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 0x01,
                                 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0xFF, 0xD9};

/* Sends the JPEG through the talking call as MJPEG video, then the broken
 * frames, and says what came back: the loopback returns the frame at once,
 * the call refuses the broken ones (xiaotai/mjpeg.h). */
static void video(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    const xiaotai_desk_heard_t before = s_heard;
    xiaotai_call_video_t frame = {.codec = XIAOTAI_VIDEO_MJPEG, .key = true, .data = k_jpeg, .size = sizeof k_jpeg};
    const xiaotai_err_t err = xiaotai_call_send_video(&frame);
    if (err == XIAOTAI_ERR_INVALID_STATE) {
        say("没有通话在讲，视频不通");
        return;
    }
    const struct {
        size_t at, size;
    } broken[] = {{2, sizeof k_jpeg - 2U}, {0, sizeof k_jpeg - 2U}, {0, 3}};
    unsigned refused = 0;
    for (size_t i = 0; i < sizeof broken / sizeof broken[0]; ++i) {
        frame.data = k_jpeg + broken[i].at;
        frame.size = broken[i].size;
        refused += xiaotai_call_send_video(&frame) == XIAOTAI_ERR_INVALID_ARG;
    }
    char text[128];
    snprintf(text, sizeof text, "视频回环 MJPEG：发 %u 收 %u/1 帧（%u 字节），坏帧拒 %u/%u", err == XIAOTAI_OK ? 1U : 0U,
             (unsigned)(s_heard.video_frames - before.video_frames),
             (unsigned)(s_heard.video_bytes - before.video_bytes), refused,
             (unsigned)(sizeof broken / sizeof broken[0]));
    say(text);
}

/* ------------------------------------------------------------ protocol frames */

xiaotai_err_t xiaotai_desk_frame(const char *text, size_t length)
{
    xiaotai_cloud_protocol_frame frame;
    const xiaotai_err_t err = xiaotai_cloud_protocol_parse(text, length, &frame);
    if (err != XIAOTAI_OK) return err;
    /* The event copies the frame; the business task applies it. */
    const xiaotai_args_t args = {.value = (int32_t)frame.kind};
    return xiaotai_event_emit(XIAOTAI_DESK_EVENT_FRAME, &args, &frame, sizeof frame);
}

/* Says the frame the device sends back for what it did to a call and hands
 * it on (XIAOTAI_DESK_EVENT_REPLY) to whoever carries it to the service. */
static void reply(xiaotai_cloud_protocol_kind kind, uint32_t session, const char *reason)
{
    xiaotai_cloud_protocol_frame frame;
    memset(&frame, 0, sizeof frame);
    frame.kind = kind;
    frame.u.call.session = session;
    if (reason) snprintf(frame.u.call.reason, sizeof frame.u.call.reason, "%s", reason);
    char json[96], text[128];
    size_t length = 0;
    if (xiaotai_cloud_protocol_write(&frame, json, sizeof json, &length) != XIAOTAI_OK) return;
    snprintf(text, sizeof text, "回执帧 %s", json);
    say(text);
    const xiaotai_args_t args = {.value = (int32_t)kind};
    if (xiaotai_event_emit(XIAOTAI_DESK_EVENT_REPLY, &args, json, length) != XIAOTAI_OK)
        say("回执帧没能交出（事件队列满）");
}

/* Says who calls when the contacts book knows the peer. */
static void caller(const char *peer)
{
    xiaotai_contact_t contact;
    if (s_contacts == NULL || xiaotai_contacts_caller(s_contacts, peer, &contact) != XIAOTAI_OK) return;
    char text[XIAOTAI_CONTACT_NAME_MAX + XIAOTAI_CONTACT_ID_MAX + 48];
    const char *source = contact.source == XIAOTAI_CONTACT_WECHAT ? "微信" : "设备";
    snprintf(text, sizeof text, "来电联系人：%s（%s%s%s）", contact.name[0] ? contact.name : contact.id, source,
             contact.number[0] ? " " : "", contact.number);
    say(text);
}

xiaotai_err_t xiaotai_desk_contacts(const xiaotai_contacts_t *book)
{
    s_contacts = book;
    return XIAOTAI_OK;
}

/* desk.contacts: what the book holds, by source. */
static void contacts(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    if (s_contacts == NULL) {
        say("没有联系人簿");
        return;
    }
    char text[96];
    snprintf(text, sizeof text, "联系人 %u 个：设备 %u，微信 %u",
             (unsigned)xiaotai_contacts_count(s_contacts, XIAOTAI_CONTACT_ANY),
             (unsigned)xiaotai_contacts_count(s_contacts, XIAOTAI_CONTACT_DEVICE),
             (unsigned)xiaotai_contacts_count(s_contacts, XIAOTAI_CONTACT_WECHAT));
    say(text);
}

static void frame_call(const xiaotai_cloud_protocol_frame *frame)
{
    const xiaotai_cloud_protocol_call *call = &frame->u.call;
    xiaotai_call_status_t status;
    xiaotai_call_status(&status);
    xiaotai_err_t err;
    switch (frame->kind) {
    case XIAOTAI_CLOUD_PROTOCOL_CALL_INCOMING: {
        uint32_t session;
        caller(call->peer);
        if (xiaotai_call_announce(call->peer, &session) == XIAOTAI_ERR_BUSY)
            say("已有通话，第二路来电回忙音");
        return;
    }
    case XIAOTAI_CLOUD_PROTOCOL_CALL_ACCEPT:
        err = xiaotai_call_accept(call->session);
        if (err == XIAOTAI_ERR_INVALID_STATE) say("没有来电可接");
        else if (err != XIAOTAI_OK) say("设备忙，接不了来电");
        return;
    case XIAOTAI_CLOUD_PROTOCOL_CALL_REJECT:
        if (xiaotai_call_reject(call->session) != XIAOTAI_OK) say("没有来电可拒");
        return;
    default: /* XIAOTAI_CLOUD_PROTOCOL_CALL_HANGUP */
        /* Before it was accepted here, a hangup is the caller giving up. */
        err = status.state == XIAOTAI_CALL_RINGING || status.state == XIAOTAI_CALL_WAITING
                  ? xiaotai_call_peer_cancel(call->session)
                  : xiaotai_call_hangup(call->session);
        if (err != XIAOTAI_OK) say("没有通话");
        return;
    }
}

static void frame_caption(const xiaotai_cloud_protocol_caption *caption)
{
    char text[XIAOTAI_CLOUD_PROTOCOL_TEXT_MAX + 48];
    if (!caption->ai || !caption->final) {
        snprintf(text, sizeof text, "%s：%s", caption->ai ? "AI 字幕（句中）" : "你说", caption->text);
        say(text);
        return;
    }
    xiaotai_ai_chat_status_t chat;
    xiaotai_ai_chat_status(&chat);
    /* The first sentence of an answer ends the user's turn. */
    if (chat.state == XIAOTAI_AI_CHAT_LISTENING) (void)xiaotai_ai_chat_think();
    if (xiaotai_ai_chat_say(caption->text, xiaotai_cloud_protocol_emotion_name(caption->emotion)) != XIAOTAI_OK)
        say("AI 没在对话，字幕不显示");
}

static void frame_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event->data || event->size != sizeof(xiaotai_cloud_protocol_frame)) return;
    xiaotai_cloud_protocol_frame frame;
    memcpy(&frame, event->data, sizeof frame);
    if (frame.kind == XIAOTAI_CLOUD_PROTOCOL_AI_CAPTION) {
        frame_caption(&frame.u.caption);
    } else if (frame.kind == XIAOTAI_CLOUD_PROTOCOL_DEVICE_PROFILE) {
        const xiaotai_cloud_protocol_profile *p = &frame.u.profile;
        char text[256];
        snprintf(text, sizeof text, "设备档案：%s / %s%s%s，固件 %s%s%s", p->chip_model, p->board_model,
                 p->hw_rev[0] ? " " : "", p->hw_rev, p->firmware_family[0] ? p->firmware_family : "",
                 p->firmware_family[0] ? " " : "", p->firmware_version);
        say(text);
    } else {
        frame_call(&frame);
    }
}

static void call_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    const char *name = event->name;
    if (!strcmp(name, XIAOTAI_EVENT_CALL_RINGING)) {
        say("来电响铃");
    } else if (!strcmp(name, XIAOTAI_EVENT_CALL_WAITING)) {
        say(room_active() ? "对讲中有来电，已转为来电提醒（对讲继续）" : "AI 对话中有来电，已转为来电提醒（AI 继续）");
    } else if (!strcmp(name, XIAOTAI_EVENT_CALL_CONNECTED)) {
        say("已接听，通话中");
        xiaotai_call_status_t status;
        xiaotai_call_status(&status);
        if (!status.outgoing) reply(XIAOTAI_CLOUD_PROTOCOL_CALL_ACCEPT, status.session, NULL);
    } else if (!strcmp(name, XIAOTAI_EVENT_CALL_ENDED)) {
        const char *why = event->args.text;
        xiaotai_call_status_t status;
        xiaotai_call_status(&status);
        if (!strcmp(why, "local")) {
            say("已挂断，设备空闲");
            reply(XIAOTAI_CLOUD_PROTOCOL_CALL_HANGUP, status.last_session, NULL);
        } else if (!strcmp(why, "missed")) {
            say("响铃超时，来电自动结束");
        } else if (!strcmp(why, "rejected")) {
            say(room_active() ? "已拒接来电，对讲继续" : ai_active() ? "已拒接来电，AI 对话继续" : "已拒接来电");
            reply(XIAOTAI_CLOUD_PROTOCOL_CALL_REJECT, status.last_session, "user");
        } else {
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
    last_state = XIAOTAI_INTERCOM_IDLE;
    last_by_call = false;
    last_talker[0] = '\0';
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
    if ((err = xiaotai_event_subscribe(XIAOTAI_DESK_EVENT_FRAME, frame_event, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_event_subscribe(XIAOTAI_INTERCOM_EVENT_STATE, intercom_event, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_event_subscribe(XIAOTAI_INTERCOM_EVENT_ENDED, intercom_event, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.room", room_command, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.ai_stop", ai_stop, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.ai", ai, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.speak", speak, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.ring", ring, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.answer", answer, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.reject", reject, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.hangup", hangup, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.contacts", contacts, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.video", video, NULL)) != XIAOTAI_OK) return err;
    return xiaotai_intent_handle("desk.media", media, NULL);
}

static void room_heard(void *ctx, const int16_t *pcm, size_t samples)
{
    (void)ctx;
    ++s_heard.room_frames;
    s_heard.room_samples += samples;
    for (size_t i = 0; i < samples; ++i) s_heard.room_energy += (uint64_t)((int32_t)pcm[i] * pcm[i]);
}

static void video_seen(void *ctx, const xiaotai_call_video_t *frame)
{
    (void)ctx;
    ++s_heard.video_frames;
    s_heard.video_keys += frame->key;
    s_heard.video_bytes += frame->size;
    if (s_video_watcher) s_video_watcher(s_video_ctx, frame);
}

void xiaotai_desk_video_watch(xiaotai_desk_video_fn watcher, void *ctx)
{
    s_video_watcher = watcher;
    s_video_ctx = ctx;
}

static void video_key_asked(void *ctx)
{
    (void)ctx;
    ++s_heard.video_key_requests;
    if (s_video_key_watcher) s_video_key_watcher(s_video_key_ctx);
}

void xiaotai_desk_video_key_watch(xiaotai_desk_video_key_fn watcher, void *ctx)
{
    s_video_key_watcher = watcher;
    s_video_key_ctx = ctx;
}

xiaotai_err_t xiaotai_desk_use_loopback(void)
{
    const xiaotai_call_config_t config = {
        .ring_timeout_ms = XIAOTAI_DESK_RING_MS,
        .audio_out = heard,
        .video_out = video_seen,
        .video_key = video_key_asked,
    };
    const xiaotai_intercom_config_t room = {
        .audio_out = room_heard};
    const xiaotai_err_t err = xiaotai_call_configure(&config);
    if (err) return err;
    const xiaotai_err_t room_err = xiaotai_intercom_configure(&room);
    if (room_err) return room_err;
    call_use_sim(&s_loopback);
    intercom_use_sim(&s_room_loopback);
    return XIAOTAI_OK;
}

const xiaotai_module_t *xiaotai_desk_module(xiaotai_desk_say_fn say_fn, void *ctx)
{
    static const char *const depends[] = {"call", "ai_chat", "intercom", NULL};
    static const xiaotai_module_t desk = {
        .name = "desk", .depends = depends, .init = desk_init};
    s_say = say_fn;
    s_say_ctx = ctx;
    return &desk;
}
