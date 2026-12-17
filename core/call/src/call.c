// SPDX-License-Identifier: MIT
/* Call module: include/xiaotai/call.h. Plain C11, owner task only, no
 * allocation. */
#include "xiaotai/call.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/media.h"
#include "xiaotai/mjpeg.h"
#include "xiaotai/rtc_session.h"

#define DEFAULT_RING_MS 45000U
#define RETRY_MS 20U
#define ID_MAX 65U
#define SECRET_MAX 97U
#define ENDPOINT_MAX 129U

typedef struct {
    const char *name; /* one of the XIAOTAI_EVENT_CALL_* literals */
    xiaotai_args_t args;
    bool terminal;
} notice_t;

static struct {
    /* Configuration (glue). */
    xiaotai_rtc_backend_t backend;
    char device_id[ID_MAX], device_secret[SECRET_MAX], endpoint[ENDPOINT_MAX];
    uint32_t ring_ms;
    void (*audio_out)(void *ctx, const int16_t *pcm, size_t samples);
    void *audio_ctx;
    void (*video_out)(void *ctx, const xiaotai_call_video_t *frame);
    void *video_ctx;
    void (*video_key)(void *ctx);
    void *video_key_ctx;
    /* Owner task. */
    bool running;
    xiaotai_rtc_session_t rtc;
    bool rtc_ready;
    xiaotai_call_status_t status;
    char token[XIAOTAI_CALL_TOKEN_MAX];
    uint32_t next_session;
    uint32_t activity;     /* the "call" activity while held, else 0 */
    uint32_t ring_timer;
    uint32_t rtc_owner;    /* the call the RTC session's current call belongs to, 0: none */
    notice_t outbox[XIAOTAI_CALL_OUTBOX];
    size_t outbox_head, outbox_count;
    uint32_t retry_timer;
    uint32_t poll_timer;
    xiaotai_media_bridge_t media; /* open exactly while a call talks */
    uint32_t media_ts;            /* timestamp of the next frame sent, ms */
    bool video_key_due;           /* the call's video waits for a key frame */
} s;

static void finish(xiaotai_call_end_t reason);

/* ----------------------------------------------------------------- outbox */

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
        s.outbox_head = (s.outbox_head + 1U) % XIAOTAI_CALL_OUTBOX;
        --s.outbox_count;
    }
}

static void notice(const char *name, uint32_t session, const char *text, bool terminal)
{
    if (s.outbox_count == XIAOTAI_CALL_OUTBOX) {
        ++s.status.notices_lost;
        return;
    }
    notice_t *n = &s.outbox[(s.outbox_head + s.outbox_count) % XIAOTAI_CALL_OUTBOX];
    *n = (notice_t){.name = name, .args = {.value = (int32_t)session}, .terminal = terminal};
    snprintf(n->args.text, sizeof n->args.text, "%s", text ? text : "");
    ++s.outbox_count;
    /* Keep the order: nothing overtakes what is already waiting. */
    if (!s.retry_timer) flush();
}

/* ---------------------------------------------------------------- helpers */

static bool copy(char *out, size_t capacity, const char *text)
{
    if (!text) {
        out[0] = '\0';
        return true;
    }
    const size_t length = strlen(text);
    if (length >= capacity) return false;
    memcpy(out, text, length + 1U);
    return true;
}

static uint32_t resolve(uint32_t session)
{
    if (s.status.state == XIAOTAI_CALL_IDLE) return 0;
    return session == 0 || session == s.status.session ? s.status.session : 0;
}

static xiaotai_err_t stale(void)
{
    ++s.status.stale_calls;
    return XIAOTAI_ERR_INVALID_STATE;
}

static void revoked(uint32_t id, xiaotai_revoke_t why, void *ctx);

static const xiaotai_activity_t ACTIVITY = {
    .name = "call",
    .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK,
    .revoked = revoked,
};

static void ring_timeout(void *ctx)
{
    const uint32_t session = (uint32_t)(uintptr_t)ctx;
    s.ring_timer = 0;
    if (session != s.status.session ||
        (s.status.state != XIAOTAI_CALL_RINGING && s.status.state != XIAOTAI_CALL_WAITING)) {
        ++s.status.stale_events;
        return;
    }
    finish(XIAOTAI_CALL_END_MISSED);
}

static void cancel_ring(void)
{
    if (s.ring_timer) xiaotai_timer_cancel(s.ring_timer);
    s.ring_timer = 0;
}

static uint32_t new_session(const char *peer, const char *token, bool outgoing)
{
    if (!++s.next_session) ++s.next_session;
    s.status.session = s.next_session;
    s.status.outgoing = outgoing;
    snprintf(s.status.peer, sizeof s.status.peer, "%s", peer);
    snprintf(s.token, sizeof s.token, "%s", token ? token : "");
    return s.status.session;
}

/* The call is over: stop the ring, release the RTC call and the audio, then
 * tell. Runs once per call. */
static void finish(xiaotai_call_end_t reason)
{
    if (s.status.state == XIAOTAI_CALL_IDLE) return;
    const xiaotai_call_state_t was = s.status.state;
    const uint32_t session = s.status.session;
    s.status.state = XIAOTAI_CALL_IDLE;
    cancel_ring();
    /* Nothing reaches audio_out after this: late frames count as dropped. */
    if (xiaotai_media_bridge_close(&s.media)) ++s.status.media_closes;
    if (s.rtc_owner == session &&
        (was == XIAOTAI_CALL_DIALING || was == XIAOTAI_CALL_CONNECTING || was == XIAOTAI_CALL_TALKING)) {
        /* Its RTC end comes back later (or now) and is recognised as old. */
        (void)xiaotai_rtc_session_hangup(&s.rtc);
    }
    if (s.activity) {
        xiaotai_activity_set_generation(s.activity, 0);
        const uint32_t id = s.activity;
        s.activity = 0;
        xiaotai_activity_end(id);
    }
    s.status.session = 0;
    s.status.last_session = session;
    s.status.last_end = reason;
    s.token[0] = '\0';
    ++s.status.ended;
    notice(XIAOTAI_EVENT_CALL_ENDED, session, xiaotai_call_end_name(reason), true);
}

/* Asks the RTC stack for the link of the current call. */
static void connect_link(void)
{
    const uint32_t session = s.status.session;
    if (!s.rtc_ready || xiaotai_rtc_session_state(&s.rtc) != XIAOTAI_RTC_SESSION_READY) {
        finish(XIAOTAI_CALL_END_FAILED);
        return;
    }
    s.rtc_owner = session;
    if (xiaotai_rtc_session_dial(&s.rtc, s.status.peer, s.token[0] ? s.token : NULL) != XIAOTAI_OK) {
        s.rtc_owner = 0;
        if (s.status.session == session) finish(XIAOTAI_CALL_END_FAILED);
    }
}

/* ------------------------------------------------------------- RTC events */

static xiaotai_call_end_t end_of(xiaotai_rtc_end_t reason, bool outgoing)
{
    switch (reason) {
    case XIAOTAI_RTC_END_LOCAL: return XIAOTAI_CALL_END_LOCAL;
    case XIAOTAI_RTC_END_REMOTE: return XIAOTAI_CALL_END_PEER_HANGUP;
    case XIAOTAI_RTC_END_TIMEOUT: return outgoing ? XIAOTAI_CALL_END_NO_ANSWER : XIAOTAI_CALL_END_NETWORK;
    case XIAOTAI_RTC_END_REFUSED: return XIAOTAI_CALL_END_PEER_REJECT;
    default: return XIAOTAI_CALL_END_NETWORK;
    }
}

static void on_rtc(void *ctx, const xiaotai_rtc_session_event_t *event)
{
    (void)ctx;
    const bool current = s.rtc_owner && s.rtc_owner == s.status.session &&
                         (s.status.state == XIAOTAI_CALL_DIALING || s.status.state == XIAOTAI_CALL_CONNECTING ||
                          s.status.state == XIAOTAI_CALL_TALKING);
    switch (event->kind) {
    case XIAOTAI_RTC_SESSION_EVENT_READY: s.rtc_ready = true; break;
    case XIAOTAI_RTC_SESSION_EVENT_STOPPED:
        s.rtc_ready = false;
        s.rtc_owner = 0;
        if (current) finish(XIAOTAI_CALL_END_NETWORK);
        break;
    case XIAOTAI_RTC_SESSION_EVENT_CONNECTED:
        if (!current) {
            /* Answered after the call was given up: release the link. */
            ++s.status.stale_events;
            s.rtc_owner = 0;
            (void)xiaotai_rtc_session_hangup(&s.rtc);
            break;
        }
        s.status.state = XIAOTAI_CALL_TALKING;
        ++s.status.connected;
        if (xiaotai_media_bridge_open(&s.media) == XIAOTAI_OK) ++s.status.media_opens;
        s.media_ts = 0;
        s.video_key_due = true;
        if (s.activity) xiaotai_activity_set_generation(s.activity, s.status.session);
        notice(XIAOTAI_EVENT_CALL_CONNECTED, s.status.session, s.status.peer, false);
        break;
    case XIAOTAI_RTC_SESSION_EVENT_ENDED: {
        const uint32_t owner = s.rtc_owner;
        s.rtc_owner = 0;
        if (!current) {
            /* An RTC call the module left; old only once another call runs
             * (its own echo during finish() is not). */
            if (owner && s.status.session && owner != s.status.session) ++s.status.stale_events;
            break;
        }
        finish(end_of(event->reason, s.status.outgoing));
        break;
    }
    case XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST:
        if (!current || s.status.state != XIAOTAI_CALL_TALKING) {
            ++s.status.stale_events;
            break;
        }
        ++s.status.video_key_requests;
        s.video_key_due = true; /* the peer cannot use a delta frame until then */
        if (s.video_key) s.video_key(s.video_key_ctx);
        break;
    case XIAOTAI_RTC_SESSION_EVENT_FRAME: {
        if (event->frame && event->frame->media == XIAOTAI_RTC_MEDIA_VIDEO) {
            if (!current || s.status.state != XIAOTAI_CALL_TALKING || !event->size) {
                ++s.status.video_dropped;
                break;
            }
            if (event->frame->codec == XIAOTAI_RTC_VIDEO_MJPEG &&
                xiaotai_mjpeg_check(event->data, event->size) != XIAOTAI_MJPEG_OK) {
                ++s.status.video_rejected;
                break;
            }
            const xiaotai_call_video_t video = {
                .codec = (xiaotai_rtc_video_codec_t)event->frame->codec, .key = event->frame->key,
                .timestamp_ms = event->frame->timestamp_ms, .data = event->data, .size = event->size};
            ++s.status.video_received;
            s.status.video_keys_received += video.key;
            s.status.video_bytes_received += video.size;
            if (s.video_out) s.video_out(s.video_ctx, &video);
            break;
        }
        int16_t pcm[2U * XIAOTAI_MEDIA_NET_FRAME_MAX];
        size_t samples = 0;
        if (!current || s.status.state != XIAOTAI_CALL_TALKING || !event->frame ||
            event->frame->media != XIAOTAI_RTC_MEDIA_AUDIO ||
            xiaotai_media_bridge_downlink(&s.media, event->data, event->size, pcm, sizeof pcm / sizeof pcm[0],
                                          &samples) != XIAOTAI_OK) {
            ++s.status.frames_dropped;
            break;
        }
        ++s.status.frames_received;
        if (s.audio_out) s.audio_out(s.audio_ctx, pcm, samples);
        break;
    }
    }
}

/* Delivers what a queuing backend holds; runs while the RTC stack does. */
static void poll_rtc(void *ctx)
{
    (void)ctx;
    s.poll_timer = 0;
    if (!s.running) return;
    s.status.polled += xiaotai_rtc_session_poll(&s.rtc);
    if (xiaotai_rtc_session_state(&s.rtc) != XIAOTAI_RTC_SESSION_IDLE &&
        xiaotai_timer_start(XIAOTAI_CALL_POLL_MS, poll_rtc, NULL, &s.poll_timer) != XIAOTAI_OK)
        s.poll_timer = 0;
}

/* ------------------------------------------------------- framework events */

static void revoked(uint32_t id, xiaotai_revoke_t why, void *ctx)
{
    (void)ctx;
    if (id != s.activity) return;
    s.activity = 0; /* already gone: finish must not end it */
    finish(why == XIAOTAI_REVOKE_SYSTEM ? XIAOTAI_CALL_END_SYSTEM : XIAOTAI_CALL_END_PREEMPTED);
}

static void on_presence(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (event->args.value != 0) return;
    if (s.status.state == XIAOTAI_CALL_RINGING || s.status.state == XIAOTAI_CALL_WAITING ||
        s.status.state == XIAOTAI_CALL_DIALING || s.status.state == XIAOTAI_CALL_CONNECTING)
        finish(XIAOTAI_CALL_END_NETWORK);
}

/* ------------------------------------------------------------ the module */

static xiaotai_err_t call_init(void)
{
    s.running = true;
    s.rtc_ready = false;
    s.rtc_owner = s.activity = s.ring_timer = s.retry_timer = s.poll_timer = 0;
    xiaotai_media_bridge_init(&s.media);
    s.outbox_head = s.outbox_count = 0;
    memset(&s.status, 0, sizeof s.status);
    s.token[0] = '\0';
    if (s.backend.ops) {
        const xiaotai_rtc_session_config_t config = {.backend = s.backend, .observer = on_rtc};
        const xiaotai_err_t err = xiaotai_rtc_session_init(&s.rtc, &config);
        if (err != XIAOTAI_OK) return err;
    }
    return xiaotai_event_subscribe(XIAOTAI_CALL_PRESENCE_EVENT, on_presence, NULL);
}

static void call_start(void)
{
    if (!s.backend.ops) return;
    const xiaotai_rtc_start_t options = {
        .device_id = s.device_id,
        .device_secret = s.device_secret[0] ? s.device_secret : NULL,
        .endpoint = s.endpoint[0] ? s.endpoint : NULL,
        .links = 1,
    };
    if (xiaotai_rtc_session_start(&s.rtc, &options) == XIAOTAI_OK && xiaotai_rtc_session_needs_poll(&s.rtc) &&
        xiaotai_timer_start(XIAOTAI_CALL_POLL_MS, poll_rtc, NULL, &s.poll_timer) != XIAOTAI_OK)
        s.poll_timer = 0;
}

xiaotai_err_t xiaotai_call_configure(const xiaotai_call_config_t *config)
{
    if (s.running && xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    s.running = false;
    const xiaotai_call_config_t none = {0};
    if (!config) config = &none;
    if (config->backend.ops && (!xiaotai_rtc_backend_valid(&config->backend) || !config->device_id ||
                                !*config->device_id))
        return XIAOTAI_ERR_INVALID_ARG;
    char id[ID_MAX], secret[SECRET_MAX], endpoint[ENDPOINT_MAX];
    if (!copy(id, sizeof id, config->device_id) || !copy(secret, sizeof secret, config->device_secret) ||
        !copy(endpoint, sizeof endpoint, config->endpoint))
        return XIAOTAI_ERR_INVALID_ARG;
    s.backend = config->backend;
    memcpy(s.device_id, id, sizeof id);
    memcpy(s.device_secret, secret, sizeof secret);
    memcpy(s.endpoint, endpoint, sizeof endpoint);
    s.ring_ms = config->ring_timeout_ms ? config->ring_timeout_ms : DEFAULT_RING_MS;
    s.audio_out = config->audio_out;
    s.audio_ctx = config->audio_ctx;
    s.video_out = config->video_out;
    s.video_ctx = config->video_ctx;
    s.video_key = config->video_key;
    s.video_key_ctx = config->video_key_ctx;
    return XIAOTAI_OK;
}

const xiaotai_module_t *xiaotai_call_module(void)
{
    static const xiaotai_priority_t ranks[] = {{"call", 3}, {0}};
    static const xiaotai_module_t module = {
        .name = "call", .init = call_init, .start = call_start, .activities = ranks};
    if (!s.ring_ms) s.ring_ms = DEFAULT_RING_MS;
    return &module;
}

/* ----------------------------------------------------------------- calls */

static bool valid_peer(const char *peer)
{
    return peer && *peer && strlen(peer) < XIAOTAI_CALL_PEER_MAX;
}

xiaotai_err_t xiaotai_call_announce(const char *peer, const char *token, uint32_t *session)
{
    if (!valid_peer(peer) || !session || (token && strlen(token) >= XIAOTAI_CALL_TOKEN_MAX))
        return XIAOTAI_ERR_INVALID_ARG;
    *session = 0;
    if (!s.running) return XIAOTAI_ERR_INVALID_STATE;
    if (s.status.state != XIAOTAI_CALL_IDLE) {
        ++s.status.busy_refused;
        return XIAOTAI_ERR_BUSY;
    }
    const uint32_t id = new_session(peer, token, false);
    ++s.status.announced;
    /* Ring only into an idle device; otherwise wait as a notice. */
    const bool idle = !xiaotai_activity_active() && xiaotai_activity_begin(&ACTIVITY, &s.activity) == XIAOTAI_OK;
    if (!idle) s.activity = 0;
    s.status.state = idle ? XIAOTAI_CALL_RINGING : XIAOTAI_CALL_WAITING;
    if (!idle) ++s.status.waiting_notices;
    if (xiaotai_timer_start(s.ring_ms, ring_timeout, (void *)(uintptr_t)id, &s.ring_timer) != XIAOTAI_OK)
        s.ring_timer = 0;
    notice(idle ? XIAOTAI_EVENT_CALL_RINGING : XIAOTAI_EVENT_CALL_WAITING, id, s.status.peer, false);
    *session = id;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_call_dial(const char *peer, const char *token, uint32_t *session)
{
    if (!valid_peer(peer) || !session || (token && strlen(token) >= XIAOTAI_CALL_TOKEN_MAX))
        return XIAOTAI_ERR_INVALID_ARG;
    *session = 0;
    if (!s.running) return XIAOTAI_ERR_INVALID_STATE;
    if (s.status.state != XIAOTAI_CALL_IDLE) {
        ++s.status.busy_refused;
        return XIAOTAI_ERR_BUSY;
    }
    uint32_t activity = 0;
    if (xiaotai_activity_begin(&ACTIVITY, &activity) != XIAOTAI_OK) return XIAOTAI_ERR_BUSY;
    s.activity = activity;
    const uint32_t id = new_session(peer, token, true);
    ++s.status.dialled;
    s.status.state = XIAOTAI_CALL_DIALING;
    notice(XIAOTAI_EVENT_CALL_DIALING, id, s.status.peer, false);
    *session = id;
    connect_link();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_call_accept(uint32_t session)
{
    if (!s.running) return XIAOTAI_ERR_INVALID_STATE;
    if (!resolve(session) ||
        (s.status.state != XIAOTAI_CALL_RINGING && s.status.state != XIAOTAI_CALL_WAITING))
        return stale();
    if (s.status.state == XIAOTAI_CALL_WAITING) {
        /* Taking the audio ends the other session (its revoked() runs now). */
        uint32_t activity = 0;
        if (xiaotai_activity_begin(&ACTIVITY, &activity) != XIAOTAI_OK) return XIAOTAI_ERR_BUSY;
        s.activity = activity;
    }
    cancel_ring();
    s.status.state = XIAOTAI_CALL_CONNECTING;
    connect_link();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_call_reject(uint32_t session)
{
    if (!s.running) return XIAOTAI_ERR_INVALID_STATE;
    if (!resolve(session) ||
        (s.status.state != XIAOTAI_CALL_RINGING && s.status.state != XIAOTAI_CALL_WAITING))
        return stale();
    finish(XIAOTAI_CALL_END_REJECTED);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_call_hangup(uint32_t session)
{
    if (!s.running) return XIAOTAI_ERR_INVALID_STATE;
    if (!resolve(session)) return stale();
    const bool unanswered = s.status.state == XIAOTAI_CALL_RINGING || s.status.state == XIAOTAI_CALL_WAITING;
    finish(unanswered ? XIAOTAI_CALL_END_REJECTED : XIAOTAI_CALL_END_LOCAL);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_call_peer_cancel(uint32_t session)
{
    if (!s.running) return XIAOTAI_ERR_INVALID_STATE;
    if (!resolve(session) ||
        (s.status.state != XIAOTAI_CALL_RINGING && s.status.state != XIAOTAI_CALL_WAITING))
        return stale();
    finish(XIAOTAI_CALL_END_PEER_CANCEL);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_call_send_audio(const int16_t *pcm, size_t samples)
{
    if (!pcm) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.running || s.status.state != XIAOTAI_CALL_TALKING || !xiaotai_media_bridge_is_open(&s.media))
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

xiaotai_err_t xiaotai_call_send_video(const xiaotai_call_video_t *video)
{
    if (!video || (video->size && !video->data)) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.running || s.status.state != XIAOTAI_CALL_TALKING || !s.backend.ops) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_rtc_caps_t *caps = s.backend.ops->caps(s.backend.self);
    if (!caps || !caps->video || (unsigned)video->codec >= 32U || video->codec == XIAOTAI_RTC_VIDEO_NONE ||
        !(caps->video_codecs & XIAOTAI_RTC_VIDEO_BIT(video->codec)))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!video->size || video->size > XIAOTAI_CALL_VIDEO_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    if (video->codec == XIAOTAI_RTC_VIDEO_MJPEG && xiaotai_mjpeg_check(video->data, video->size) != XIAOTAI_MJPEG_OK) {
        ++s.status.video_rejected;
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (s.video_key_due && !video->key) {
        ++s.status.video_waiting_key;
        return XIAOTAI_ERR_INVALID_STATE;
    }
    const xiaotai_rtc_frame_t frame = {.media = XIAOTAI_RTC_MEDIA_VIDEO, .stream = 1, .key = video->key,
                                       .timestamp_ms = video->timestamp_ms, .codec = (uint8_t)video->codec};
    const xiaotai_err_t err = xiaotai_rtc_session_send(&s.rtc, &frame, video->data, video->size);
    if (err != XIAOTAI_OK) {
        ++s.status.video_dropped;
        s.video_key_due = true; /* the picture chain is broken until the next key frame */
        return err;
    }
    s.video_key_due = false;
    ++s.status.video_sent;
    s.status.video_keys_sent += video->key;
    s.status.video_bytes_sent += video->size;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_call_request_key(void)
{
    if (!s.running || s.status.state != XIAOTAI_CALL_TALKING || !s.backend.ops) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t err = xiaotai_rtc_session_request_key(&s.rtc, 1);
    if (err == XIAOTAI_OK) ++s.status.video_key_requests_sent;
    return err;
}

void xiaotai_call_status(xiaotai_call_status_t *status)
{
    if (status) *status = s.status;
}

const char *xiaotai_call_state_name(xiaotai_call_state_t state)
{
    switch (state) {
    case XIAOTAI_CALL_IDLE: return "idle";
    case XIAOTAI_CALL_RINGING: return "ringing";
    case XIAOTAI_CALL_WAITING: return "waiting";
    case XIAOTAI_CALL_DIALING: return "dialing";
    case XIAOTAI_CALL_CONNECTING: return "connecting";
    case XIAOTAI_CALL_TALKING: return "talking";
    }
    return "?";
}

const char *xiaotai_call_end_name(xiaotai_call_end_t reason)
{
    static const char *const names[] = {"none", "local", "rejected", "missed", "peer hangup", "peer reject",
                                        "peer cancel", "no answer", "network", "failed", "preempted", "system"};
    return (unsigned)reason < sizeof names / sizeof names[0] ? names[reason] : "?";
}
