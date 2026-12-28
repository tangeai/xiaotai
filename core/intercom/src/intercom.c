// SPDX-License-Identifier: MIT
/* Intercom room (xiaotai/intercom.h): the floor, the "room" lease, the
 * outbox of its events and the room's media link. Business state belongs to the framework owner. */
#include "../../live/feature_defaults.h"
#include "xiaotai/intercom.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/media.h"
#include "xiaotai/cloud_service.h"
#include "../../internal/cloud_sim.h"
#include "../../internal/rtc_generation.h"
#include "../../internal/rtc_link.h"
#define RTC(x) XIAOTAI_CLOUD_SERVICE_RTC_##x

#define RETRY_MS 20U

#if XIAOTAI_FEATURE_ROOM
typedef struct {
    const char *name; /* one of the XIAOTAI_INTERCOM_EVENT_* literals */
    xiaotai_args_t args;
    bool terminal;
} notice_t;

/* Configuration (glue); kept across framework restarts. */
static struct {
    xiaotai_cloud_service_session *cloud;
    cloud_sim *sim;
    bool configured;
    void (*audio_out)(void *ctx, const int16_t *pcm, size_t samples);
    void *audio_ctx;
} g;

static struct {
    bool running;
    cloud_link link;
    xiaotai_media_bridge_t media; /* open while linked, in the room and not SUSPENDED */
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
        }
    } else if (xiaotai_media_bridge_close(&s.media)) {
        ++s.status.media_closes;
    }
}

static void unlink_room(void)
{
    s.status.linked = false;
    media_follow();
    if (g.sim) g.sim->live = 0;
    cloud_link_end(&s.link);
}

static void on_rtc(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    const xiaotai_cloud_service_rtc_event *ev = event->data;
    if (event->size != sizeof *ev || !s.link.generation || ev->generation != s.link.generation) return;
    switch (ev->state) {
    case RTC(READY):
        s.link.ready = true;
        if (g.cloud) cloud_link_update(&s.link);
        break;
    case RTC(CONNECTED):
        if (!s.link.ready || s.status.linked) return;
        if (g.cloud && strcmp(event->name, ROOM_JOINED)) {
            s.link.connected = true;
            cloud_link_update(&s.link);
            return;
        }
        s.status.linked = true;
        ++s.status.links;
        media_follow();
        break;
    case RTC(ENDED):
    case RTC(CLOSED):
        ++s.status.link_failures;
        unlink_room();
        break;
    }
}

static void link_room(const xiaotai_cloud_service_access_ref *ref)
{
    if (!g.sim && !ref) return;
    s.link = (cloud_link){.session = g.cloud, .generation = business_generation(0), .dial = true, .room = true};
    if (g.sim) sim_start(g.sim, s.link.generation, on_rtc);
    else {
        s.link.ref = *ref;
        if (cloud_link_begin(&s.link)) {
            ++s.status.link_failures;
            unlink_room();
        }
    }
}
#endif

xiaotai_err_t xiaotai_intercom_send_audio(const int16_t *pcm, size_t samples)
{
#if XIAOTAI_FEATURE_ROOM
    if (!pcm) return XIAOTAI_ERR_INVALID_ARG;
    if (s.status.state != XIAOTAI_INTERCOM_TALKING || !xiaotai_media_bridge_is_open(&s.media))
        return XIAOTAI_ERR_INVALID_STATE;
    uint8_t pcma[XIAOTAI_MEDIA_NET_FRAME];
    size_t size = 0;
    xiaotai_err_t err = xiaotai_media_bridge_uplink(&s.media, pcm, samples, pcma, sizeof pcma, &size);
    if (err != XIAOTAI_OK) return err;
    if (!g.sim) return XIAOTAI_ERR_NOT_SUPPORTED;
    int16_t decoded[2U * XIAOTAI_MEDIA_NET_FRAME_MAX];
    size_t count = 0;
    err = xiaotai_media_bridge_downlink(&s.media, pcma, size, decoded, sizeof decoded / sizeof decoded[0], &count);
    if (!err) {
        ++s.status.frames_received;
        if (g.audio_out) g.audio_out(g.audio_ctx, decoded, count);
    }
    if (err == XIAOTAI_OK) ++s.status.frames_sent;
    else ++s.status.frames_dropped;
    return err;
#else
    (void)pcm;
    (void)samples;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

/* ------------------------------------------------------------------ states */

#if XIAOTAI_FEATURE_ROOM
static void enter(xiaotai_intercom_state_t state)
{
    s.status.state = state;
    if (g.cloud && s.link.generation) {
        s.link.mic = state == XIAOTAI_INTERCOM_TALKING;
        cloud_link_update(&s.link);
    }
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
    if (g.cloud) unlink_room();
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

static xiaotai_err_t join(const char *room, const xiaotai_cloud_service_access_ref *ref)
{
    if (!name_ok(room, XIAOTAI_INTERCOM_ROOM_MAX)) return XIAOTAI_ERR_INVALID_ARG;
    if (in_room() || (ref != NULL) != (g.cloud != NULL) || !s.running) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t err = take_audio();
    if (err != XIAOTAI_OK) return err;
    snprintf(s.status.room, sizeof s.status.room, "%s", room);
    s.status.talker[0] = '\0';
    s.status.members = 0;
    ++s.status.joins;
    enter(XIAOTAI_INTERCOM_LISTENING);
    link_room(ref);
    return XIAOTAI_OK;
}
#endif

xiaotai_err_t xiaotai_intercom_join(const char *room)
{
#if XIAOTAI_FEATURE_ROOM
    return join(room, NULL);
#else
    (void)room;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_intercom_join_ref(const char *room, const xiaotai_cloud_service_access_ref *ref)
{
#if XIAOTAI_FEATURE_ROOM
    if (!ref) return XIAOTAI_ERR_INVALID_ARG;
    return join(room, ref);
#else
    (void)room;
    (void)ref;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_intercom_leave(void)
{
#if XIAOTAI_FEATURE_ROOM
    if (!in_room()) return XIAOTAI_ERR_INVALID_STATE;
    finish(XIAOTAI_INTERCOM_END_LEFT);
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_intercom_closed(void)
{
#if XIAOTAI_FEATURE_ROOM
    if (!in_room()) return XIAOTAI_ERR_INVALID_STATE;
    finish(XIAOTAI_INTERCOM_END_CLOSED);
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_intercom_press(void)
{
#if XIAOTAI_FEATURE_ROOM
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
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_intercom_release(void)
{
#if XIAOTAI_FEATURE_ROOM
    if (s.status.state != XIAOTAI_INTERCOM_TALKING) return XIAOTAI_ERR_INVALID_STATE;
    enter(XIAOTAI_INTERCOM_LISTENING);
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_intercom_member(const char *member, bool joined)
{
#if XIAOTAI_FEATURE_ROOM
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
#else
    (void)member;
    (void)joined;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_intercom_remote_talk(const char *member, bool talking)
{
#if XIAOTAI_FEATURE_ROOM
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
#else
    (void)member;
    (void)talking;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

#if XIAOTAI_FEATURE_ROOM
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
#endif

void xiaotai_intercom_status(xiaotai_intercom_status_t *status)
{
#if XIAOTAI_FEATURE_ROOM
    if (status) *status = s.status;
#else
    if (status) *status = (xiaotai_intercom_status_t){0};
#endif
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
#if XIAOTAI_FEATURE_ROOM
    memset(&s, 0, sizeof s);
    xiaotai_media_bridge_init(&s.media);
    s.running = true;
    if (g.cloud) {
        xiaotai_err_t err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, on_rtc, NULL);
        if (!err) err = xiaotai_event_subscribe(LINK_FAILED, on_rtc, NULL);
        if (!err) err = xiaotai_event_subscribe(ROOM_JOINED, on_rtc, NULL);
        if (err) return err;
    }
    return xiaotai_event_subscribe(XIAOTAI_INTERCOM_CALL_ENDED, on_call_ended, NULL);
#else
    return XIAOTAI_OK;
#endif
}

void intercom_use_sim(cloud_sim *sim)
{
#if XIAOTAI_FEATURE_ROOM
    g.sim = sim;
#else
    (void)sim;
#endif
}

xiaotai_err_t xiaotai_intercom_configure_cloud(const xiaotai_intercom_cloud_config_t *config)
{
#if XIAOTAI_FEATURE_ROOM
    if (!config || !config->session) return XIAOTAI_ERR_INVALID_ARG;
    if ((s.running && xiaotai_framework_active()) || (!s.running && (g.configured || g.cloud)))
        return XIAOTAI_ERR_INVALID_STATE;
    s.running = false;
    g.configured = false;
    g.cloud = config->session;
    g.sim = NULL;
    g.audio_out = NULL;
    return XIAOTAI_OK;
#else
    (void)config;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_intercom_configure(const xiaotai_intercom_config_t *config)
{
#if XIAOTAI_FEATURE_ROOM
    if ((s.running && xiaotai_framework_active()) || (!s.running && g.cloud)) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_intercom_config_t none = {0};
    s.running = false;
    g.configured = config != NULL;
    g.cloud = NULL;
    g.sim = NULL;
    if (!config) config = &none;
    g.audio_out = config->audio_out;
    g.audio_ctx = config->audio_ctx;
    return XIAOTAI_OK;
#else
    (void)config;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

const xiaotai_module_t *xiaotai_intercom_module(void)
{
    static const xiaotai_priority_t ranks[] = {{"room", 1}, {0}};
    static const xiaotai_module_t module = {
        .name = "intercom", .init = intercom_init, .activities = ranks};
    return &module;
}
