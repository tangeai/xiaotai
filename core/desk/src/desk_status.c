// SPDX-License-Identifier: MIT
#include "xiaotai/desk_status.h"

#include <stdio.h>
#include <string.h>

#include "desk_internal.h"
#include "xiaotai/ai_chat.h"
#include "xiaotai/call.h"
#include "xiaotai/framework.h"
#include "xiaotai/intercom.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"

/* The network engine's event names (xiaotai/net.h), matched by name only. */
#define NET_UP "net.up"
#define NET_DOWN "net.down"

static const char *const k_part_names[XIAOTAI_DESK_PARTS] = {"display", "audio", "camera", "key", "touch"};

/* Written on the owner task under s_lock; read anywhere under it. */
static xiaotai_desk_status_t s_status;
static xiaotai_mutex_t s_lock;
static atomic_bool s_ready;
static bool s_lock_created;
static xiaotai_desk_status_fn s_watcher;
static void *s_watcher_ctx;

static void blank(xiaotai_desk_status_t *status)
{
    memset(status, 0, sizeof(*status));
    status->touch_x = status->touch_y = -1;
}

const char *xiaotai_desk_part_name(xiaotai_desk_part_t part)
{
    return (unsigned)part < XIAOTAI_DESK_PARTS ? k_part_names[part] : NULL;
}

void xiaotai_desk_status_watch(xiaotai_desk_status_fn watcher, void *ctx)
{
    s_watcher = watcher;
    s_watcher_ctx = ctx;
}

void xiaotai_desk_status_get(xiaotai_desk_status_t *out)
{
    if (!out) return;
    if (!atomic_load(&s_ready)) {
        blank(out);
        return;
    }
    (void)xiaotai_mutex_lock(&s_lock, XIAOTAI_WAIT_FOREVER);
    *out = s_status;
    xiaotai_mutex_unlock(&s_lock);
}

/* [owner] Applies one change and tells the watcher. */
typedef bool (*change_fn)(xiaotai_desk_status_t *status, const xiaotai_event_t *event);

static void apply(change_fn change, const xiaotai_event_t *event)
{
    xiaotai_desk_status_t copy;
    (void)xiaotai_mutex_lock(&s_lock, XIAOTAI_WAIT_FOREVER);
    const bool changed = change(&s_status, event);
    if (changed) ++s_status.revision;
    copy = s_status;
    xiaotai_mutex_unlock(&s_lock);
    if (changed && s_watcher) s_watcher(&copy, s_watcher_ctx);
}

static bool network_change(xiaotai_desk_status_t *status, const xiaotai_event_t *event)
{
    if (!strcmp(event->name, NET_UP)) {
        /* The same address again (its station address became known): no change. */
        if (status->network_up && status->network_generation == event->args.value) return false;
        status->network_known = true;
        status->network_up = true;
        status->network_generation = event->args.value;
        ++status->network_ups;
        return true;
    }
    const bool was_up = status->network_up;
    if (!was_up && status->network_known) return false;
    status->network_known = true;
    status->network_up = false;
    if (was_up) ++status->network_downs;
    return true;
}

static bool part_change(xiaotai_desk_status_t *status, const xiaotai_event_t *event)
{
    if (event->args.value < XIAOTAI_DESK_PART_UNKNOWN || event->args.value > XIAOTAI_DESK_PART_ABSENT) return false;
    for (size_t i = 0; i < XIAOTAI_DESK_PARTS; ++i) {
        if (strcmp(event->args.text, k_part_names[i])) continue;
        if (status->parts[i] == (uint8_t)event->args.value) return false;
        status->parts[i] = (uint8_t)event->args.value;
        return true;
    }
    return false;
}

static bool key_change(xiaotai_desk_status_t *status, const xiaotai_event_t *event)
{
    (void)event;
    ++status->key_presses;
    return true;
}

static bool touch_change(xiaotai_desk_status_t *status, const xiaotai_event_t *event)
{
    const uint32_t packed = (uint32_t)event->args.value;
    ++status->touches;
    status->touch_x = (int32_t)(packed >> 16);
    status->touch_y = (int32_t)(packed & 0xffffu);
    return true;
}

static bool board_change(xiaotai_desk_status_t *status, const xiaotai_event_t *event)
{
    char name[XIAOTAI_DESK_BOARD_MAX];
    size_t length = 0;
    while (length < sizeof name - 1U && event->args.text[length]) ++length;
    memcpy(name, event->args.text, length);
    name[length] = 0;
    if (!strcmp(name, status->board)) return false;
    memcpy(status->board, name, sizeof name);
    return true;
}

static bool call_change(xiaotai_desk_status_t *status, const xiaotai_event_t *event)
{
    uint8_t next = XIAOTAI_CALL_IDLE;
    if (!strcmp(event->name, XIAOTAI_EVENT_CALL_RINGING)) next = XIAOTAI_CALL_RINGING;
    else if (!strcmp(event->name, XIAOTAI_EVENT_CALL_WAITING)) next = XIAOTAI_CALL_WAITING;
    else if (!strcmp(event->name, XIAOTAI_EVENT_CALL_DIALING)) next = XIAOTAI_CALL_DIALING;
    else if (!strcmp(event->name, XIAOTAI_EVENT_CALL_CONNECTED)) next = XIAOTAI_CALL_TALKING;
    else ++status->calls_ended;
    status->call = next;
    return true;
}

static bool ai_state_change(xiaotai_desk_status_t *status, const xiaotai_event_t *event)
{
    const bool by_call = event->args.value == XIAOTAI_AI_CHAT_PAUSED && !strcmp(event->args.text, "paused:preempted");
    if (status->ai == (uint8_t)event->args.value && status->ai_paused_by_call == by_call) return false;
    status->ai = (uint8_t)event->args.value;
    status->ai_paused_by_call = by_call;
    return true;
}

/* The sentence in ASCII for the smallest font: each other UTF-8 character
 * becomes one '?'; cut to fit. */
static bool ai_subtitle_change(xiaotai_desk_status_t *status, const xiaotai_event_t *event)
{
    const char *text = event->data && event->size ? (const char *)event->data : event->args.text;
    const size_t limit = event->data && event->size ? event->size : sizeof event->args.text;
    char line[XIAOTAI_DESK_SUBTITLE_MAX];
    size_t used = 0;
    for (size_t i = 0; i < limit && text[i] && used < sizeof line - 1U; ++i) {
        const unsigned char c = (unsigned char)text[i];
        if ((c & 0xc0u) == 0x80u) continue; /* a continuation byte: its character already counted */
        line[used++] = c >= 0x20u && c < 0x7fu ? (char)c : '?';
    }
    line[used] = 0;
    ++status->ai_sentences;
    memcpy(status->ai_subtitle, line, used + 1U);
    /* The sentence itself for a screen with Chinese glyphs: cut before a
     * character that would not fit whole. */
    size_t kept = 0;
    while (kept < limit && text[kept]) {
        const unsigned char c = (unsigned char)text[kept];
        const size_t n = c < 0x80u ? 1U : (c & 0xe0u) == 0xc0u ? 2U : (c & 0xf0u) == 0xe0u ? 3U : 4U;
        if (kept + n > limit || kept + n > sizeof status->ai_text - 1U) break;
        kept += n;
    }
    memcpy(status->ai_text, text, kept);
    status->ai_text[kept] = 0;
    return true;
}

static bool ai_emotion_change(xiaotai_desk_status_t *status, const xiaotai_event_t *event)
{
    char emotion[XIAOTAI_DESK_EMOTION_MAX];
    size_t length = 0;
    while (length < sizeof emotion - 1U && event->args.text[length]) ++length;
    memcpy(emotion, event->args.text, length);
    emotion[length] = 0;
    if (!strcmp(emotion, status->ai_emotion)) return false;
    memcpy(status->ai_emotion, emotion, sizeof emotion);
    return true;
}

/* The room: its state, members and talker (in ASCII, cut to fit), or its end. */
static bool intercom_change(xiaotai_desk_status_t *status, const xiaotai_event_t *event)
{
    if (!strcmp(event->name, XIAOTAI_INTERCOM_EVENT_ENDED)) {
        ++status->intercom_rooms;
        return true;
    }
    const uint32_t packed = (uint32_t)event->args.value;
    char talker[XIAOTAI_DESK_TALKER_MAX];
    size_t used = 0;
    for (size_t i = 0; event->args.text[i] && used < sizeof talker - 1U; ++i) {
        const unsigned char c = (unsigned char)event->args.text[i];
        if ((c & 0xc0u) == 0x80u) continue;
        talker[used++] = c >= 0x20u && c < 0x7fu ? (char)c : '?';
    }
    talker[used] = 0;
    const uint8_t state = (uint8_t)(packed & 0xffu), members = (uint8_t)((packed >> 8) & 0xffu);
    const bool by_call = (packed >> 16) & 1u;
    if (status->intercom == state && status->intercom_members == members && status->intercom_by_call == by_call &&
        !strcmp(status->intercom_talker, talker))
        return false;
    status->intercom = state;
    status->intercom_members = members;
    status->intercom_by_call = by_call;
    memcpy(status->intercom_talker, talker, used + 1U);
    return true;
}

typedef struct {
    const char *name;
    change_fn change;
} input_t;

static const input_t k_inputs[] = {
    {NET_UP, network_change},
    {NET_DOWN, network_change},
    {XIAOTAI_DESK_EVENT_PART, part_change},
    {XIAOTAI_DESK_EVENT_KEY, key_change},
    {XIAOTAI_DESK_EVENT_TOUCH, touch_change},
    {XIAOTAI_DESK_EVENT_BOARD, board_change},
    {XIAOTAI_EVENT_CALL_RINGING, call_change},
    {XIAOTAI_EVENT_CALL_WAITING, call_change},
    {XIAOTAI_EVENT_CALL_DIALING, call_change},
    {XIAOTAI_EVENT_CALL_CONNECTED, call_change},
    {XIAOTAI_EVENT_CALL_ENDED, call_change},
    {XIAOTAI_AI_CHAT_EVENT_STATE, ai_state_change},
    {XIAOTAI_AI_CHAT_EVENT_SUBTITLE, ai_subtitle_change},
    {XIAOTAI_AI_CHAT_EVENT_EMOTION, ai_emotion_change},
    {XIAOTAI_INTERCOM_EVENT_STATE, intercom_change},
    {XIAOTAI_INTERCOM_EVENT_ENDED, intercom_change},
};

static void on_event(const xiaotai_event_t *event, void *ctx) { apply(((const input_t *)ctx)->change, event); }

xiaotai_err_t desk_status_init(void)
{
    if (!s_lock_created) {
        const xiaotai_err_t err = xiaotai_mutex_init(&s_lock);
        if (err != XIAOTAI_OK) return err;
        s_lock_created = true;
    }
    (void)xiaotai_mutex_lock(&s_lock, XIAOTAI_WAIT_FOREVER);
    blank(&s_status);
    s_status.revision = 1;
    xiaotai_mutex_unlock(&s_lock);
    atomic_store(&s_ready, true);
    for (size_t i = 0; i < sizeof k_inputs / sizeof k_inputs[0]; ++i) {
        const xiaotai_err_t err = xiaotai_event_subscribe(k_inputs[i].name, on_event, (void *)&k_inputs[i]);
        if (err != XIAOTAI_OK) return err;
    }
    return XIAOTAI_OK;
}

/* ---------------------------------------------------------------- reports */

static xiaotai_err_t emit(const char *name, int32_t value, const char *text)
{
    xiaotai_args_t args = {.value = value};
    if (text) snprintf(args.text, sizeof args.text, "%s", text);
    return xiaotai_event_emit(name, &args, NULL, 0);
}

xiaotai_err_t xiaotai_desk_report_part(xiaotai_desk_part_t part, xiaotai_desk_part_state_t state)
{
    const char *name = xiaotai_desk_part_name(part);
    if (!name || (unsigned)state > XIAOTAI_DESK_PART_ABSENT) return XIAOTAI_ERR_INVALID_ARG;
    return emit(XIAOTAI_DESK_EVENT_PART, (int32_t)state, name);
}

xiaotai_err_t xiaotai_desk_report_key(const char *role) { return emit(XIAOTAI_DESK_EVENT_KEY, 0, role); }

xiaotai_err_t xiaotai_desk_report_touch(uint16_t x, uint16_t y)
{
    return emit(XIAOTAI_DESK_EVENT_TOUCH, (int32_t)(((uint32_t)x << 16) | y), NULL);
}

xiaotai_err_t xiaotai_desk_report_board(const char *name)
{
    if (!name) return XIAOTAI_ERR_INVALID_ARG;
    return emit(XIAOTAI_DESK_EVENT_BOARD, 0, name);
}

/* ------------------------------------------------------------------ lines */

static const char *part_word(uint8_t state)
{
    switch (state) {
    case XIAOTAI_DESK_PART_READY: return "OK";
    case XIAOTAI_DESK_PART_FAILED: return "FAIL";
    case XIAOTAI_DESK_PART_ABSENT: return "NONE";
    default: return "--";
    }
}

static uint8_t parts_tone(const uint8_t *states, size_t count)
{
    bool all_ready = true;
    for (size_t i = 0; i < count; ++i) {
        if (states[i] == XIAOTAI_DESK_PART_FAILED) return XIAOTAI_DESK_TONE_BAD;
        all_ready = all_ready && states[i] == XIAOTAI_DESK_PART_READY;
    }
    return all_ready ? XIAOTAI_DESK_TONE_GOOD : XIAOTAI_DESK_TONE_PLAIN;
}

static void upper(char *text)
{
    for (; *text; ++text) {
        if (*text >= 'a' && *text <= 'z') *text = (char)(*text - 'a' + 'A');
        else if ((unsigned char)*text < 0x20 || (unsigned char)*text > 0x7e) *text = '?';
    }
}

void xiaotai_desk_status_lines(const xiaotai_desk_status_t *s, xiaotai_desk_status_line_t lines[XIAOTAI_DESK_STATUS_LINES])
{
    xiaotai_desk_status_t none;
    if (!s) {
        blank(&none);
        s = &none;
    }
    const size_t n = XIAOTAI_DESK_STATUS_LINE_MAX;
    snprintf(lines[0].text, n, "XIAOTAI 3.0 %s", s->board[0] ? s->board : "");
    lines[0].tone = XIAOTAI_DESK_TONE_TITLE;

    if (!s->network_known) {
        snprintf(lines[1].text, n, "WI-FI  --");
        lines[1].tone = XIAOTAI_DESK_TONE_PLAIN;
    } else if (s->network_up) {
        snprintf(lines[1].text, n, "WI-FI  UP  ADDRESS #%ld", (long)s->network_generation);
        lines[1].tone = XIAOTAI_DESK_TONE_GOOD;
    } else {
        snprintf(lines[1].text, n, "WI-FI  DOWN");
        lines[1].tone = XIAOTAI_DESK_TONE_BAD;
    }
    snprintf(lines[2].text, n, "UP %lu  DOWN %lu", (unsigned long)s->network_ups, (unsigned long)s->network_downs);
    lines[2].tone = XIAOTAI_DESK_TONE_QUIET;

    snprintf(lines[3].text, n, "DISPLAY %s  AUDIO %s  CAMERA %s", part_word(s->parts[XIAOTAI_DESK_DISPLAY]),
             part_word(s->parts[XIAOTAI_DESK_AUDIO]), part_word(s->parts[XIAOTAI_DESK_CAMERA]));
    lines[3].tone = parts_tone(s->parts, 3);

    snprintf(lines[4].text, n, "KEY %s  PRESSES %lu", part_word(s->parts[XIAOTAI_DESK_KEY]),
             (unsigned long)s->key_presses);
    lines[4].tone = parts_tone(&s->parts[XIAOTAI_DESK_KEY], 1);

    if (s->touches) {
        /* Coordinates come as 16 bits (desk.touch). */
        snprintf(lines[5].text, n, "TOUCH %s  %lu AT %hu,%hu", part_word(s->parts[XIAOTAI_DESK_TOUCH]),
                 (unsigned long)s->touches, (unsigned short)s->touch_x, (unsigned short)s->touch_y);
    } else {
        snprintf(lines[5].text, n, "TOUCH %s  0", part_word(s->parts[XIAOTAI_DESK_TOUCH]));
    }
    lines[5].tone = parts_tone(&s->parts[XIAOTAI_DESK_TOUCH], 1);

    /* Counters wrap in the line so it always fits: at most 37 characters. */
    snprintf(lines[6].text, n, "CALL %s  ENDED %u  UPD %u", xiaotai_call_state_name((xiaotai_call_state_t)s->call),
             (unsigned)(s->calls_ended % 1000U), (unsigned)(s->revision % 100000U));
    lines[6].tone = s->call == XIAOTAI_CALL_TALKING ? XIAOTAI_DESK_TONE_GOOD
                    : s->call == XIAOTAI_CALL_IDLE  ? XIAOTAI_DESK_TONE_QUIET
                                                    : XIAOTAI_DESK_TONE_PLAIN;

    /* The AI chat: its state and emotion, then its last sentence. While the
     * device is in an intercom room the line shows the room instead. */
    const xiaotai_ai_chat_state_t ai = (xiaotai_ai_chat_state_t)s->ai;
    const xiaotai_intercom_state_t room = (xiaotai_intercom_state_t)s->intercom;
    if (room != XIAOTAI_INTERCOM_IDLE) {
        if (room == XIAOTAI_INTERCOM_SUSPENDED)
            snprintf(lines[7].text, n, "ROOM PAUSED BY CALL");
        else if (room == XIAOTAI_INTERCOM_RECEIVING)
            snprintf(lines[7].text, n, "ROOM RX %s  MEMBERS %u", s->intercom_talker, (unsigned)s->intercom_members);
        else
            snprintf(lines[7].text, n, "ROOM %s  MEMBERS %u", xiaotai_intercom_state_name(room),
                     (unsigned)s->intercom_members);
    } else if (ai == XIAOTAI_AI_CHAT_PAUSED && s->ai_paused_by_call)
        snprintf(lines[7].text, n, "AI PAUSED BY CALL");
    else if (s->ai_emotion[0] && ai != XIAOTAI_AI_CHAT_IDLE)
        snprintf(lines[7].text, n, "AI %s  %s", xiaotai_ai_chat_state_name(ai), s->ai_emotion);
    else
        snprintf(lines[7].text, n, "AI %s", xiaotai_ai_chat_state_name(ai));
    if (room != XIAOTAI_INTERCOM_IDLE)
        lines[7].tone = room == XIAOTAI_INTERCOM_TALKING || room == XIAOTAI_INTERCOM_RECEIVING ? XIAOTAI_DESK_TONE_GOOD
                                                                                               : XIAOTAI_DESK_TONE_PLAIN;
    else
        lines[7].tone = ai == XIAOTAI_AI_CHAT_SPEAKING ? XIAOTAI_DESK_TONE_GOOD
                        : ai == XIAOTAI_AI_CHAT_IDLE   ? XIAOTAI_DESK_TONE_QUIET
                                                       : XIAOTAI_DESK_TONE_PLAIN;
    snprintf(lines[8].text, n, "SAYS %s", s->ai_subtitle[0] ? s->ai_subtitle : "--");
    lines[8].tone = s->ai_subtitle[0] ? XIAOTAI_DESK_TONE_PLAIN : XIAOTAI_DESK_TONE_QUIET;
    for (size_t i = 0; i < XIAOTAI_DESK_STATUS_LINES; ++i) upper(lines[i].text);
}
