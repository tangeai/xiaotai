// SPDX-License-Identifier: MIT
/* Intercom room (xiaotai/intercom.h): the floor, the "room" lease, the
 * outbox of its events and the room's media link. Owner task only; nothing
 * allocated. */
#include "xiaotai/intercom.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/media.h"
#include "xiaotai/rtc_session.h"

#define RETRY_MS 20U

typedef struct {
    const char *name; /* one of the XIAOTAI_INTERCOM_EVENT_* literals */
    xiaotai_args_t args;
    bool terminal;
} notice_t;

/* Configuration (glue); kept across framework restarts. */
static struct {
    xiaotai_rtc_backend_t backend;
    char device_id[XIAOTAI_INTERCOM_ID_MAX];
    void (*audio_out)(void *ctx, const int16_t *pcm, size_t samples);
    void *audio_ctx;
} g;

static struct {
    bool running;
    xiaotai_rtc_session_t rtc;
    bool rtc_ready;
    uint32_t poll_timer;
    xiaotai_media_bridge_t media; /* open while linked, in the room and not SUSPENDED */
    uint32_t media_ts;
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

/* ------------------------------------------------------------------- media */

static bool media_wanted(void)
{
    return s.status.linked && s.status.state != XIAOTAI_INTERCOM_IDLE &&
           s.status.state != XIAOTAI_INTERCOM_SUSPENDED;
}

/* Opens or closes the bridge to match the room's state. */
static void media_follow(void)
{
    if (media_wanted()) {
        if (!xiaotai_media_bridge_is_open(&s.media) && xiaotai_media_bridge_open(&s.media) == XIAOTAI_OK) {
            ++s.status.media_opens;
            s.media_ts = 0;
        }
    } else if (xiaotai_media_bridge_close(&s.media)) {
        ++s.status.media_closes;
    }
}

static void link_room(void)
{
    if (!g.backend.ops) return;
    if (!s.rtc_ready || xiaotai_rtc_session_state(&s.rtc) != XIAOTAI_RTC_SESSION_READY ||
        xiaotai_rtc_session_dial(&s.rtc, s.status.room, NULL) != XIAOTAI_OK)
        ++s.status.link_failures;
}

static void unlink_room(void)
{
    s.status.linked = false;
    media_follow();
    const xiaotai_rtc_session_state_t state = xiaotai_rtc_session_state(&s.rtc);
    if (g.backend.ops && (state == XIAOTAI_RTC_SESSION_DIALING || state == XIAOTAI_RTC_SESSION_TALKING))
        (void)xiaotai_rtc_session_hangup(&s.rtc);
}

static void on_rtc(void *ctx, const xiaotai_rtc_session_event_t *event)
{
    (void)ctx;
    switch (event->kind) {
    case XIAOTAI_RTC_SESSION_EVENT_READY: s.rtc_ready = true; break;
    case XIAOTAI_RTC_SESSION_EVENT_STOPPED:
        s.rtc_ready = false;
        if (s.status.linked) ++s.status.link_failures;
        s.status.linked = false;
        media_follow();
        break;
    case XIAOTAI_RTC_SESSION_EVENT_CONNECTED:
        if (s.status.state == XIAOTAI_INTERCOM_IDLE) {
            (void)xiaotai_rtc_session_hangup(&s.rtc); /* left before the link came up */
            break;
        }
        s.status.linked = true;
        ++s.status.links;
        media_follow();
        break;
    case XIAOTAI_RTC_SESSION_EVENT_ENDED:
        if (s.status.linked || (s.status.state != XIAOTAI_INTERCOM_IDLE && event->reason != XIAOTAI_RTC_END_LOCAL))
            ++s.status.link_failures;
        s.status.linked = false;
        media_follow();
        break;
    case XIAOTAI_RTC_SESSION_EVENT_FRAME: {
        int16_t pcm[2U * XIAOTAI_MEDIA_NET_FRAME_MAX];
        size_t samples = 0;
        if (!xiaotai_media_bridge_is_open(&s.media) || !event->frame ||
            event->frame->media != XIAOTAI_RTC_MEDIA_AUDIO ||
            xiaotai_media_bridge_downlink(&s.media, event->data, event->size, pcm, sizeof pcm / sizeof pcm[0],
                                          &samples) != XIAOTAI_OK) {
            ++s.status.frames_dropped;
            break;
        }
        ++s.status.frames_received;
        if (g.audio_out) g.audio_out(g.audio_ctx, pcm, samples);
        break;
    }
    case XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST: break; /* audio only: no picture to key */
    }
}

static void poll_rtc(void *ctx)
{
    (void)ctx;
    s.poll_timer = 0;
    if (!s.running) return;
    s.status.polled += xiaotai_rtc_session_poll(&s.rtc);
    if (xiaotai_rtc_session_state(&s.rtc) != XIAOTAI_RTC_SESSION_IDLE &&
        xiaotai_timer_start(XIAOTAI_INTERCOM_POLL_MS, poll_rtc, NULL, &s.poll_timer) != XIAOTAI_OK)
        s.poll_timer = 0;
}

xiaotai_err_t xiaotai_intercom_send_audio(const int16_t *pcm, size_t samples)
{
    if (!pcm) return XIAOTAI_ERR_INVALID_ARG;
    if (s.status.state != XIAOTAI_INTERCOM_TALKING || !xiaotai_media_bridge_is_open(&s.media))
        return XIAOTAI_ERR_INVALID_STATE;
    uint8_t pcma[XIAOTAI_MEDIA_NET_FRAME];
    size_t size = 0;
    xiaotai_err_t err = xiaotai_media_bridge_uplink(&s.media, pcm, samples, pcma, sizeof pcma, &size);
    if (err != XIAOTAI_OK) return err;
    const xiaotai_rtc_frame_t frame = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .timestamp_ms = s.media_ts};
    s.media_ts += XIAOTAI_MEDIA_FRAME_MS;
    err = xiaotai_rtc_session_send(&s.rtc, &frame, pcma, size);
    if (err == XIAOTAI_OK) ++s.status.frames_sent;
    else ++s.status.frames_dropped;
    return err;
}

/* ------------------------------------------------------------------ states */

static void enter(xiaotai_intercom_state_t state)
{
    s.status.state = state;
    if (state != XIAOTAI_INTERCOM_SUSPENDED) s.status.suspended_by_call = false;
    media_follow();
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
    s.status.state = XIAOTAI_INTERCOM_IDLE; /* before the link goes: its echo finds the room left */
    unlink_room();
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
    link_room();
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
    xiaotai_media_bridge_init(&s.media);
    s.running = true;
    if (g.backend.ops) {
        const xiaotai_rtc_session_config_t config = {.backend = g.backend, .observer = on_rtc};
        const xiaotai_err_t err = xiaotai_rtc_session_init(&s.rtc, &config);
        if (err != XIAOTAI_OK) return err;
    }
    return xiaotai_event_subscribe(XIAOTAI_INTERCOM_CALL_ENDED, on_call_ended, NULL);
}

static void intercom_start(void)
{
    if (!g.backend.ops) return;
    const xiaotai_rtc_start_t options = {.device_id = g.device_id, .links = 1};
    if (xiaotai_rtc_session_start(&s.rtc, &options) == XIAOTAI_OK && xiaotai_rtc_session_needs_poll(&s.rtc) &&
        xiaotai_timer_start(XIAOTAI_INTERCOM_POLL_MS, poll_rtc, NULL, &s.poll_timer) != XIAOTAI_OK)
        s.poll_timer = 0;
}

xiaotai_err_t xiaotai_intercom_configure(const xiaotai_intercom_config_t *config)
{
    if (s.running && xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    s.running = false;
    const xiaotai_intercom_config_t none = {0};
    if (!config) config = &none;
    if (config->backend.ops &&
        (!xiaotai_rtc_backend_valid(&config->backend) || !config->device_id || !*config->device_id ||
         strlen(config->device_id) >= sizeof g.device_id))
        return XIAOTAI_ERR_INVALID_ARG;
    g.backend = config->backend;
    snprintf(g.device_id, sizeof g.device_id, "%s", config->device_id ? config->device_id : "");
    g.audio_out = config->audio_out;
    g.audio_ctx = config->audio_ctx;
    return XIAOTAI_OK;
}

const xiaotai_module_t *xiaotai_intercom_module(void)
{
    static const xiaotai_priority_t ranks[] = {{"room", 1}, {0}};
    static const xiaotai_module_t module = {
        .name = "intercom", .init = intercom_init, .start = intercom_start, .activities = ranks};
    return &module;
}
