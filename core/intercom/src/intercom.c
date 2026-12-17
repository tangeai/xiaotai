// SPDX-License-Identifier: MIT
/* Intercom room (xiaotai/intercom.h): the floor, the "room" lease and the
 * outbox of its events. Owner task only; nothing allocated. */
#include "xiaotai/intercom.h"

#include <stdio.h>
#include <string.h>

#define RETRY_MS 20U

typedef struct {
    const char *name; /* one of the XIAOTAI_INTERCOM_EVENT_* literals */
    xiaotai_args_t args;
    bool terminal;
} notice_t;

static struct {
    xiaotai_intercom_status_t status;
    uint32_t lease;  /* the "room" activity while we hold it */
    notice_t outbox[XIAOTAI_INTERCOM_OUTBOX];
    size_t outbox_head, outbox_count;
    uint32_t retry_timer;
} s;

/* ------------------------------------------------------------------ outbox */

static void flush(void);

static void retry(void *ctx)
{
    (void)ctx;
    s.retry_timer = 0;
    flush();
}

static void flush(void)
{
    while (s.outbox_count) {
        const notice_t *n = &s.outbox[s.outbox_head];
        const xiaotai_err_t sent = n->terminal ? xiaotai_event_emit_owner_terminal(n->name, &n->args, NULL, 0)
                                               : xiaotai_event_emit(n->name, &n->args, NULL, 0);
        if (sent != XIAOTAI_OK && sent != XIAOTAI_ERR_INVALID_STATE) {
            ++s.status.notices_retried;
            if (!s.retry_timer && xiaotai_timer_start(RETRY_MS, retry, NULL, &s.retry_timer) != XIAOTAI_OK)
                s.retry_timer = 0;
            return;
        }
        s.outbox_head = (s.outbox_head + 1U) % XIAOTAI_INTERCOM_OUTBOX;
        --s.outbox_count;
    }
}

static void notice(const char *name, int32_t value, const char *text, bool terminal)
{
    if (s.outbox_count == XIAOTAI_INTERCOM_OUTBOX) {
        /* Never the end: it replaces the newest state notice instead. */
        if (!terminal) {
            ++s.status.notices_lost;
            return;
        }
        --s.outbox_count;
        ++s.status.notices_lost;
    }
    notice_t *n = &s.outbox[(s.outbox_head + s.outbox_count) % XIAOTAI_INTERCOM_OUTBOX];
    *n = (notice_t){.name = name, .args = {.value = value}, .terminal = terminal};
    snprintf(n->args.text, sizeof n->args.text, "%s", text ? text : "");
    ++s.outbox_count;
    /* Keep the order: nothing overtakes what is already waiting. */
    if (!s.retry_timer) flush();
}

/* ------------------------------------------------------------------ states */

static void enter(xiaotai_intercom_state_t state)
{
    s.status.state = state;
    if (state != XIAOTAI_INTERCOM_SUSPENDED) s.status.suspended_by_call = false;
    const int32_t value = (int32_t)state | (int32_t)s.status.members << 8 |
                          (int32_t)(s.status.suspended_by_call ? 1 : 0) << 16;
    notice(XIAOTAI_INTERCOM_EVENT_STATE, value, state == XIAOTAI_INTERCOM_RECEIVING ? s.status.talker : "", false);
}

static void release(void)
{
    if (s.lease) xiaotai_activity_end(s.lease);
    s.lease = 0;
    s.status.holds_audio = false;
}

static void finish(xiaotai_intercom_end_t reason)
{
    release();
    s.status.room[0] = s.status.talker[0] = '\0';
    s.status.members = 0;
    memset(s.status.member, 0, sizeof s.status.member);
    s.status.suspended_by_call = false;
    ++s.status.ended;
    enter(XIAOTAI_INTERCOM_IDLE);
    notice(XIAOTAI_INTERCOM_EVENT_ENDED, (int32_t)reason, xiaotai_intercom_end_name(reason), true);
}

static void revoked(uint32_t id, xiaotai_revoke_t reason, void *ctx)
{
    (void)ctx;
    if (id != s.lease) return;
    s.lease = 0;
    s.status.holds_audio = false;
    if (s.status.state == XIAOTAI_INTERCOM_IDLE) return;
    if (reason != XIAOTAI_REVOKE_PREEMPTED) {
        finish(XIAOTAI_INTERCOM_END_SYSTEM);
        return;
    }
    ++s.status.preempted;
    /* The floor goes with the audio; who else talks is kept. */
    if (s.status.state == XIAOTAI_INTERCOM_TALKING) s.status.talker[0] = '\0';
    s.status.suspended_by_call = true;
    enter(XIAOTAI_INTERCOM_SUSPENDED);
}

static xiaotai_err_t take_audio(void)
{
    static const xiaotai_activity_t activity = {
        .name = "room", .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT, .revoked = revoked};
    const xiaotai_err_t err = xiaotai_activity_begin(&activity, &s.lease);
    if (err != XIAOTAI_OK) {
        s.lease = 0;
        if (err == XIAOTAI_ERR_BUSY) ++s.status.busy_refused;
        return err;
    }
    s.status.holds_audio = true;
    return XIAOTAI_OK;
}

static bool name_ok(const char *text, size_t capacity)
{
    if (!text || !*text) return false;
    size_t n = 0;
    for (; text[n]; ++n)
        if (n + 1U >= capacity || (unsigned char)text[n] < 0x20U || text[n] == 0x7f) return false;
    return true;
}

static int find_member(const char *member)
{
    for (unsigned i = 0; i < s.status.members; ++i)
        if (!strcmp(s.status.member[i], member)) return (int)i;
    return -1;
}

static bool in_room(void)
{
    return s.status.state != XIAOTAI_INTERCOM_IDLE;
}

/* ---------------------------------------------------------------- requests */

xiaotai_err_t xiaotai_intercom_join(const char *room)
{
    if (!name_ok(room, XIAOTAI_INTERCOM_ROOM_MAX)) return XIAOTAI_ERR_INVALID_ARG;
    if (in_room()) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t err = take_audio();
    if (err != XIAOTAI_OK) return err;
    snprintf(s.status.room, sizeof s.status.room, "%s", room);
    s.status.talker[0] = '\0';
    s.status.members = 0;
    ++s.status.joins;
    enter(XIAOTAI_INTERCOM_LISTENING);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_intercom_leave(void)
{
    if (!in_room()) return XIAOTAI_ERR_INVALID_STATE;
    finish(XIAOTAI_INTERCOM_END_LEFT);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_intercom_closed(void)
{
    if (!in_room()) return XIAOTAI_ERR_INVALID_STATE;
    finish(XIAOTAI_INTERCOM_END_CLOSED);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_intercom_press(void)
{
    switch (s.status.state) {
    case XIAOTAI_INTERCOM_LISTENING:
        ++s.status.talks;
        s.status.talker[0] = '\0';
        enter(XIAOTAI_INTERCOM_TALKING);
        return XIAOTAI_OK;
    case XIAOTAI_INTERCOM_TALKING: return XIAOTAI_OK;
    case XIAOTAI_INTERCOM_RECEIVING: ++s.status.floor_denied; return XIAOTAI_ERR_BUSY;
    default: return XIAOTAI_ERR_INVALID_STATE;
    }
}

xiaotai_err_t xiaotai_intercom_release(void)
{
    if (s.status.state != XIAOTAI_INTERCOM_TALKING) return XIAOTAI_ERR_INVALID_STATE;
    enter(XIAOTAI_INTERCOM_LISTENING);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_intercom_member(const char *member, bool joined)
{
    if (!name_ok(member, XIAOTAI_INTERCOM_MEMBER_MAX)) return XIAOTAI_ERR_INVALID_ARG;
    if (!in_room()) return XIAOTAI_ERR_INVALID_STATE;
    const int at = find_member(member);
    if (joined) {
        if (at >= 0) return XIAOTAI_OK;
        if (s.status.members >= XIAOTAI_INTERCOM_MEMBERS) {
            ++s.status.members_refused;
            return XIAOTAI_ERR_NO_MEM;
        }
        snprintf(s.status.member[s.status.members], XIAOTAI_INTERCOM_MEMBER_MAX, "%s", member);
        ++s.status.members;
    } else {
        if (at < 0) return XIAOTAI_OK;
        const bool talked = !strcmp(s.status.talker, member);
        for (unsigned i = (unsigned)at; i + 1U < s.status.members; ++i)
            memcpy(s.status.member[i], s.status.member[i + 1U], XIAOTAI_INTERCOM_MEMBER_MAX);
        --s.status.members;
        memset(s.status.member[s.status.members], 0, XIAOTAI_INTERCOM_MEMBER_MAX);
        if (talked) {
            s.status.talker[0] = '\0';
            if (s.status.state == XIAOTAI_INTERCOM_RECEIVING) {
                enter(XIAOTAI_INTERCOM_LISTENING);
                return XIAOTAI_OK;
            }
        }
    }
    enter(s.status.state); /* the member count changed */
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_intercom_remote_talk(const char *member, bool talking)
{
    if (!name_ok(member, XIAOTAI_INTERCOM_MEMBER_MAX)) return XIAOTAI_ERR_INVALID_ARG;
    if (!in_room()) return XIAOTAI_ERR_INVALID_STATE;
    if (find_member(member) < 0) return XIAOTAI_ERR_NOT_FOUND;
    const bool is_talker = !strcmp(s.status.talker, member);
    if (talking) {
        if (is_talker) return XIAOTAI_OK;
        if (s.status.state == XIAOTAI_INTERCOM_TALKING || s.status.talker[0]) {
            ++s.status.collisions;
            return XIAOTAI_OK;
        }
        snprintf(s.status.talker, sizeof s.status.talker, "%s", member);
        if (s.status.state == XIAOTAI_INTERCOM_LISTENING) enter(XIAOTAI_INTERCOM_RECEIVING);
        return XIAOTAI_OK;
    }
    if (!is_talker) return XIAOTAI_OK;
    s.status.talker[0] = '\0';
    if (s.status.state == XIAOTAI_INTERCOM_RECEIVING) enter(XIAOTAI_INTERCOM_LISTENING);
    return XIAOTAI_OK;
}

/* The call that took the audio ended: listen again (or keep waiting when the
 * audio is still not given). */
static void on_call_ended(const xiaotai_event_t *event, void *ctx)
{
    (void)event;
    (void)ctx;
    if (s.status.state != XIAOTAI_INTERCOM_SUSPENDED || !s.status.suspended_by_call) return;
    if (take_audio() != XIAOTAI_OK) return;
    ++s.status.resumed;
    enter(s.status.talker[0] ? XIAOTAI_INTERCOM_RECEIVING : XIAOTAI_INTERCOM_LISTENING);
}

void xiaotai_intercom_status(xiaotai_intercom_status_t *status)
{
    if (status) *status = s.status;
}

const char *xiaotai_intercom_state_name(xiaotai_intercom_state_t state)
{
    switch (state) {
    case XIAOTAI_INTERCOM_IDLE: return "idle";
    case XIAOTAI_INTERCOM_LISTENING: return "listening";
    case XIAOTAI_INTERCOM_TALKING: return "talking";
    case XIAOTAI_INTERCOM_RECEIVING: return "receiving";
    case XIAOTAI_INTERCOM_SUSPENDED: return "suspended";
    }
    return "unknown";
}

const char *xiaotai_intercom_end_name(xiaotai_intercom_end_t reason)
{
    switch (reason) {
    case XIAOTAI_INTERCOM_END_LEFT: return "left";
    case XIAOTAI_INTERCOM_END_CLOSED: return "closed";
    case XIAOTAI_INTERCOM_END_SYSTEM: return "system";
    }
    return "unknown";
}

static xiaotai_err_t intercom_init(void)
{
    memset(&s, 0, sizeof s);
    return xiaotai_event_subscribe(XIAOTAI_INTERCOM_CALL_ENDED, on_call_ended, NULL);
}

const xiaotai_module_t *xiaotai_intercom_module(void)
{
    static const xiaotai_priority_t ranks[] = {{"room", 1}, {0}};
    static const xiaotai_module_t module = {.name = "intercom", .init = intercom_init, .activities = ranks};
    return &module;
}
