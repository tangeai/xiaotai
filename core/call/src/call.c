// SPDX-License-Identifier: MIT
/* Call module: include/xiaotai/call.h. Business state belongs to the framework owner. */
#include "../../live/feature_defaults.h"
#include "xiaotai/call.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/media.h"
#include "xiaotai/mjpeg.h"
#include "xiaotai/cloud_service.h"
#include "../../internal/cloud_sim.h"
#include "cloud_link.h"
#define RTC(x) XIAOTAI_CLOUD_SERVICE_RTC_##x

#if defined(XIAOTAI_PRODUCT_RING_TIMEOUT_S) && XIAOTAI_PRODUCT_RING_TIMEOUT_S > 0
#define DEFAULT_RING_MS (XIAOTAI_PRODUCT_RING_TIMEOUT_S * 1000U)
#else
#define DEFAULT_RING_MS 45000U
#endif
#define RETRY_MS 20U
#define SIM_POLL_MS 10U

#if CORE_DEVICE_CALL
typedef struct {
    const char *name; /* one of the XIAOTAI_EVENT_CALL_* literals */
    xiaotai_args_t args;
    bool terminal;
} notice_t;

static struct {
    /* Configuration (glue). */
    xiaotai_cloud_service_session *cloud;
    cloud_sim *sim;
    bool configured;
    xiaotai_video_mode_t video_mode;
    uint32_t ring_ms;
    void (*audio_out)(void *ctx, const int16_t *pcm, size_t samples);
    void *audio_ctx;
    void (*video_out)(void *ctx, const xiaotai_call_video_t *frame);
    void *video_ctx;
    void (*video_key)(void *ctx);
    void *video_key_ctx;
    /* Owner task. */
    bool running;
    cloud_link link;
    uint64_t retired_generation;
    xiaotai_cloud_service_rtc_end_reason reason;
    xiaotai_call_status_t status;
    uint32_t next_session;
    uint32_t activity;     /* the "call" activity while held, else 0 */
    uint32_t ring_timer;
    notice_t outbox[XIAOTAI_CALL_OUTBOX];
    size_t outbox_head, outbox_count;
    uint32_t retry_timer;
    uint32_t poll_timer;
    xiaotai_media_bridge_t media; /* open exactly while a call talks */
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

static uint32_t new_session(const char *peer, bool outgoing)
{
    if (!++s.next_session) ++s.next_session;
    s.status.session = s.next_session;
    s.status.outgoing = outgoing;
    snprintf(s.status.peer, sizeof s.status.peer, "%s", peer);
    s.reason = RTC(END_UNKNOWN);
    return s.status.session;
}

/* The call is over: stop the ring, release the RTC call and the audio, then
 * tell. Runs once per call. */
static void finish(xiaotai_call_end_t reason)
{
    if (s.status.state == XIAOTAI_CALL_IDLE) return;
    const uint32_t session = s.status.session;
    s.status.state = XIAOTAI_CALL_IDLE;
    cancel_ring();
    /* Nothing reaches audio_out after this: late frames count as dropped. */
    if (xiaotai_media_bridge_close(&s.media)) ++s.status.media_closes;
    if (s.link.generation) s.retired_generation = s.link.generation;
    cloud_link_end(&s.link);
    if (s.sim) {
        s.sim->live = 0;
        s.sim->dropped += s.sim->count;
        s.sim->count = 0;
    }
    if (s.poll_timer) xiaotai_timer_cancel(s.poll_timer);
    s.poll_timer = 0;
    if (s.activity) {
        xiaotai_activity_set_generation(s.activity, 0);
        const uint32_t id = s.activity;
        s.activity = 0;
        xiaotai_activity_end(id);
    }
    s.status.session = 0;
    s.status.last_session = session;
    s.status.last_end = reason;
    ++s.status.ended;
    notice(XIAOTAI_EVENT_CALL_ENDED, session, xiaotai_call_end_name(reason), true);
}

static void on_rtc(const xiaotai_event_t *event, void *ctx);

static void connect_link(void)
{
    s.link.generation = business_generation(0);
    if (s.sim) sim_start(s.sim, s.link.generation, on_rtc);
    else if (!s.link.session || cloud_link_begin(&s.link)) finish(XIAOTAI_CALL_END_FAILED);
}

static xiaotai_call_end_t end_of(xiaotai_cloud_service_rtc_end_reason reason, bool outgoing)
{
    switch (reason) {
    case XIAOTAI_CLOUD_SERVICE_RTC_END_LOCAL: return XIAOTAI_CALL_END_LOCAL;
    case XIAOTAI_CLOUD_SERVICE_RTC_END_REMOTE: return XIAOTAI_CALL_END_PEER_HANGUP;
    case XIAOTAI_CLOUD_SERVICE_RTC_END_TIMEOUT: return outgoing ? XIAOTAI_CALL_END_NO_ANSWER : XIAOTAI_CALL_END_NETWORK;
    case XIAOTAI_CLOUD_SERVICE_RTC_END_REFUSED: return XIAOTAI_CALL_END_PEER_REJECT;
    case RTC(END_FAILED): return XIAOTAI_CALL_END_FAILED;
    default: return XIAOTAI_CALL_END_NETWORK;
    }
}

static void on_rtc(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!strcmp(event->name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL)) {
        const xiaotai_cloud_service_rtc_ended_event *d = event->data;
        if (event->size == sizeof *d && s.link.generation && d->event.generation == s.link.generation &&
            d->event.state == RTC(ENDED)) s.reason = d->reason;
        return;
    }
#if XIAOTAI_FEATURE_VIDEO_CALL
    if (!strcmp(event->name, XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY)) {
        const xiaotai_cloud_service_rtc_key_event *key = event->data;
        if (event->size != sizeof *key || key->generation != s.link.generation ||
            s.status.state != XIAOTAI_CALL_TALKING) return;
        ++s.status.video_key_requests;
        s.video_key_due = true;
        if (s.video_key) s.video_key(s.video_key_ctx);
        return;
    }
#endif

    const xiaotai_cloud_service_rtc_event *ev = event->data;
    if (event->size != sizeof *ev) return;
    if (!s.link.generation || ev->generation != s.link.generation) {
        /* The bus also carries room, view and AI generations. Only count
         * a late result for a link which this module actually owned. */
        if (ev->generation && ev->generation == s.retired_generation) {
            if (s.status.session) ++s.status.stale_events;
            if (ev->state == RTC(ENDED) || ev->state == RTC(CLOSED)) s.retired_generation = 0;
        }
        return;
    }
    switch (ev->state) {
    case RTC(READY):
        s.link.ready = true;
        if (s.cloud) cloud_link_update(&s.link);
        break;
    case RTC(CONNECTED):
        if (!s.link.ready || s.link.connected) return;
        s.link.connected = true;
        s.status.state = XIAOTAI_CALL_TALKING;
        ++s.status.connected;
        if (xiaotai_media_bridge_open(&s.media) == XIAOTAI_OK) ++s.status.media_opens;
        s.video_key_due = true;
        if (s.activity) xiaotai_activity_set_generation(s.activity, s.status.session);
        notice(XIAOTAI_EVENT_CALL_CONNECTED, s.status.session, s.status.peer, false);
        break;
    case RTC(ENDED):
        if (!strcmp(event->name, LINK_FAILED)) finish(XIAOTAI_CALL_END_FAILED);
        else finish(end_of(s.reason, s.status.outgoing));
        s.retired_generation = 0;
        break;
    case RTC(CLOSED):
        finish(XIAOTAI_CALL_END_NETWORK);
        s.retired_generation = 0;
        break;
    }
}

#if XIAOTAI_FEATURE_VIDEO_CALL
static void picture(const xiaotai_call_video_t *video)
{
    if (s.status.state != XIAOTAI_CALL_TALKING || !video->size) {
        ++s.status.video_dropped;
        return;
    }
    if ((video->codec != XIAOTAI_VIDEO_H264 && video->codec != XIAOTAI_VIDEO_MJPEG) ||
        (video->codec == XIAOTAI_VIDEO_MJPEG && xiaotai_mjpeg_check(video->data, video->size) != XIAOTAI_MJPEG_OK)) {
        ++s.status.video_rejected;
        return;
    }
    ++s.status.video_received;
    s.status.video_keys_received += video->key;
    s.status.video_bytes_received += video->size;
    if (s.video_out) s.video_out(s.video_ctx, video);
}
#endif

static void hear(const uint8_t *data, size_t size)
{
    int16_t pcm[2U * XIAOTAI_MEDIA_NET_FRAME_MAX];
    size_t samples = 0;
    if (xiaotai_media_bridge_downlink(&s.media, data, size, pcm, sizeof pcm / sizeof pcm[0], &samples)) {
        ++s.status.frames_dropped;
        return;
    }
    ++s.status.frames_received;
    if (s.audio_out) s.audio_out(s.audio_ctx, pcm, samples);
}

static void poll_sim(void *ctx)
{
    (void)ctx;
    s.poll_timer = 0;
    for (unsigned i = 0; i < s.sim->count; ++i) {
        ++s.status.polled;
        ++s.sim->polled;
        hear(s.sim->audio[i], XIAOTAI_MEDIA_NET_FRAME);
    }
    s.sim->count = 0;
}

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
#endif

static xiaotai_err_t call_init(void)
{
#if CORE_DEVICE_CALL
    s.running = true;
    s.link = (cloud_link){0};
    s.retired_generation = 0;
    s.activity = s.ring_timer = s.retry_timer = s.poll_timer = 0;
    xiaotai_media_bridge_init(&s.media);
    s.outbox_head = s.outbox_count = 0;
    memset(&s.status, 0, sizeof s.status);
    if (s.cloud) {
        xiaotai_err_t err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, on_rtc, NULL);
        if (!err) err = xiaotai_event_subscribe(LINK_FAILED, on_rtc, NULL);
        if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL, on_rtc, NULL);
#if XIAOTAI_FEATURE_VIDEO_CALL
        if (!err) err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_KEY, on_rtc, NULL);
#endif

        if (err) return err;
    }
    return xiaotai_event_subscribe(XIAOTAI_CALL_PRESENCE_EVENT, on_presence, NULL);
#else
    return XIAOTAI_OK;
#endif
}

void call_use_sim(cloud_sim *sim)
{
#if CORE_DEVICE_CALL
    s.sim = sim;
#if XIAOTAI_FEATURE_VIDEO_CALL
    sim->picture = picture;
#else
    sim->picture = NULL;
#endif
#else
    (void)sim;
#endif
}

xiaotai_err_t xiaotai_call_configure_cloud(const xiaotai_call_cloud_config_t *config)
{
#if CORE_DEVICE_CALL
    if (!config || !config->session || (unsigned)config->video_mode > XIAOTAI_VIDEO_H265)
        return XIAOTAI_ERR_INVALID_ARG;
    if (config->video_mode == XIAOTAI_VIDEO_H265) return XIAOTAI_ERR_NOT_SUPPORTED;
    if ((s.running && xiaotai_framework_active()) || (!s.running && (s.configured || s.cloud)))
        return XIAOTAI_ERR_INVALID_STATE;
    s.running = false;
    s.configured = false;
    s.cloud = config->session;
    s.sim = NULL;
    s.video_mode = XIAOTAI_FEATURE_VIDEO_CALL ? config->video_mode : XIAOTAI_VIDEO_OFF;
    s.audio_out = NULL;
    s.video_out = NULL;
    s.video_key = NULL;
    s.ring_ms = config->ring_timeout_ms ? config->ring_timeout_ms : DEFAULT_RING_MS;
    return XIAOTAI_OK;
#else
    (void)config;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_call_configure(const xiaotai_call_config_t *config)
{
#if CORE_DEVICE_CALL
    if ((s.running && xiaotai_framework_active()) || (!s.running && s.cloud)) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_call_config_t none = {0};
    s.running = false;
    s.configured = config != NULL;
    s.cloud = NULL;
    s.sim = NULL;
    if (!config) config = &none;
    s.ring_ms = config->ring_timeout_ms ? config->ring_timeout_ms : DEFAULT_RING_MS;
    s.audio_out = config->audio_out;
    s.audio_ctx = config->audio_ctx;
    s.video_out = config->video_out;
    s.video_ctx = config->video_ctx;
    s.video_key = config->video_key;
    s.video_key_ctx = config->video_key_ctx;
    return XIAOTAI_OK;
#else
    (void)config;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

const xiaotai_module_t *xiaotai_call_module(void)
{
    static const xiaotai_priority_t ranks[] = {{"call", 3}, {0}};
    static const xiaotai_module_t module = {
        .name = "call", .init = call_init, .activities = ranks};
#if CORE_DEVICE_CALL
    if (!s.ring_ms) s.ring_ms = DEFAULT_RING_MS;
#endif
    return &module;
}

/* ----------------------------------------------------------------- calls */

#if CORE_DEVICE_CALL
static bool valid_peer(const char *peer)
{
    return peer && *peer && strlen(peer) < XIAOTAI_CALL_PEER_MAX;
}

static xiaotai_err_t announce(const char *peer, uint32_t *session,
                              const xiaotai_cloud_service_access_ref *ref, bool cloud)
{
    if (!valid_peer(peer) || !session)
        return XIAOTAI_ERR_INVALID_ARG;
    *session = 0;
    if (!s.running || cloud != (s.cloud != NULL)) return XIAOTAI_ERR_INVALID_STATE;
    if (s.status.state != XIAOTAI_CALL_IDLE) {
        ++s.status.busy_refused;
        return XIAOTAI_ERR_BUSY;
    }
    s.link = (cloud_link){.session = s.cloud, .dial = ref != NULL};
    if (ref) s.link.ref = *ref;
    const uint32_t id = new_session(peer, false);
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

static xiaotai_err_t dial(const char *peer, uint32_t *session,
                              const xiaotai_cloud_service_access_ref *ref, bool cloud)
{
    if (!valid_peer(peer) || !session)
        return XIAOTAI_ERR_INVALID_ARG;
    *session = 0;
    if (!s.running || cloud != (s.cloud != NULL)) return XIAOTAI_ERR_INVALID_STATE;
    if (s.status.state != XIAOTAI_CALL_IDLE) {
        ++s.status.busy_refused;
        return XIAOTAI_ERR_BUSY;
    }
    uint32_t activity = 0;
    if (xiaotai_activity_begin(&ACTIVITY, &activity) != XIAOTAI_OK) return XIAOTAI_ERR_BUSY;
    s.activity = activity;
    s.link = (cloud_link){.session = s.cloud, .dial = ref != NULL};
    if (ref) s.link.ref = *ref;
    const uint32_t id = new_session(peer, true);
    ++s.status.dialled;
    s.status.state = XIAOTAI_CALL_DIALING;
    notice(XIAOTAI_EVENT_CALL_DIALING, id, s.status.peer, false);
    *session = id;
    connect_link();
    return XIAOTAI_OK;
}
#endif

xiaotai_err_t xiaotai_call_announce(const char *peer, uint32_t *session)
{
#if CORE_DEVICE_CALL
    return announce(peer, session, NULL, false);
#else
    (void)peer;
    (void)session;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_call_dial(const char *peer, uint32_t *session)
{
#if CORE_DEVICE_CALL
    return dial(peer, session, NULL, false);
#else
    (void)peer;
    (void)session;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_call_announce_ref(const char *peer, const xiaotai_cloud_service_access_ref *ref, uint32_t *session)
{
#if CORE_DEVICE_CALL
    if (!ref) return XIAOTAI_ERR_INVALID_ARG;
    return announce(peer, session, ref, true);
#else
    (void)peer;
    (void)ref;
    (void)session;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_call_dial_ref(const char *peer, const xiaotai_cloud_service_access_ref *ref, uint32_t *session)
{
#if CORE_DEVICE_CALL
    return dial(peer, session, ref, true);
#else
    (void)peer;
    (void)ref;
    (void)session;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_call_accept(uint32_t session)
{
#if CORE_DEVICE_CALL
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
#else
    (void)session;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_call_reject(uint32_t session)
{
#if CORE_DEVICE_CALL
    if (!s.running) return XIAOTAI_ERR_INVALID_STATE;
    if (!resolve(session) ||
        (s.status.state != XIAOTAI_CALL_RINGING && s.status.state != XIAOTAI_CALL_WAITING))
        return stale();
    finish(XIAOTAI_CALL_END_REJECTED);
    return XIAOTAI_OK;
#else
    (void)session;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_call_hangup(uint32_t session)
{
#if CORE_DEVICE_CALL
    if (!s.running) return XIAOTAI_ERR_INVALID_STATE;
    if (!resolve(session)) return stale();
    const bool unanswered = s.status.state == XIAOTAI_CALL_RINGING || s.status.state == XIAOTAI_CALL_WAITING;
    finish(unanswered ? XIAOTAI_CALL_END_REJECTED : XIAOTAI_CALL_END_LOCAL);
    return XIAOTAI_OK;
#else
    (void)session;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_call_peer_cancel(uint32_t session)
{
#if CORE_DEVICE_CALL
    if (!s.running) return XIAOTAI_ERR_INVALID_STATE;
    if (!resolve(session) ||
        (s.status.state != XIAOTAI_CALL_RINGING && s.status.state != XIAOTAI_CALL_WAITING))
        return stale();
    finish(XIAOTAI_CALL_END_PEER_CANCEL);
    return XIAOTAI_OK;
#else
    (void)session;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_call_send_audio(const int16_t *pcm, size_t samples)
{
#if CORE_DEVICE_CALL
    if (!pcm) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.running || s.status.state != XIAOTAI_CALL_TALKING || !xiaotai_media_bridge_is_open(&s.media))
        return XIAOTAI_ERR_INVALID_STATE;
    uint8_t pcma[XIAOTAI_MEDIA_NET_FRAME];
    size_t size = 0;
    xiaotai_err_t err = xiaotai_media_bridge_uplink(&s.media, pcm, samples, pcma, sizeof pcma, &size);
    if (err != XIAOTAI_OK) return err;
    if (!s.sim) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!s.sim->defer_frames) hear(pcma, size);
    else if (s.sim->count == 3) err = XIAOTAI_ERR_BUSY;
    else {
        if (!s.poll_timer) err = xiaotai_timer_start(SIM_POLL_MS, poll_sim, NULL, &s.poll_timer);
        if (!err) memcpy(s.sim->audio[s.sim->count++], pcma, size);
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

xiaotai_err_t xiaotai_call_send_video(const xiaotai_call_video_t *video)
{
#if XIAOTAI_FEATURE_VIDEO_CALL
    if (!video || (video->size && !video->data)) return XIAOTAI_ERR_INVALID_ARG;
    if (!s.running || s.status.state != XIAOTAI_CALL_TALKING) return XIAOTAI_ERR_INVALID_STATE;
    if (!s.sim || (video->codec != XIAOTAI_VIDEO_H264 && video->codec != XIAOTAI_VIDEO_MJPEG))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!video->size || video->size > XIAOTAI_CALL_VIDEO_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    if (video->codec == XIAOTAI_VIDEO_MJPEG && xiaotai_mjpeg_check(video->data, video->size) != XIAOTAI_MJPEG_OK) {
        ++s.status.video_rejected;
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (s.video_key_due && !video->key) {
        ++s.status.video_waiting_key;
        return XIAOTAI_ERR_INVALID_STATE;
    }
    const xiaotai_err_t err = s.sim->defer_frames && video->size > 320 ? XIAOTAI_ERR_INVALID_SIZE : XIAOTAI_OK;
    if (!err) picture(video);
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
#else
    (void)video;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_call_request_key(void)
{
#if XIAOTAI_FEATURE_VIDEO_CALL
    if (!s.running || s.status.state != XIAOTAI_CALL_TALKING) return XIAOTAI_ERR_INVALID_STATE;
    if (s.sim) {
        ++s.sim->key_requests;
        sim_key(s.sim);
    } else {
        if (s.video_mode == XIAOTAI_VIDEO_OFF) return XIAOTAI_ERR_NOT_SUPPORTED;
        s.link.key = true;
        cloud_link_update(&s.link);
        s.link.key = false;
    }
    ++s.status.video_key_requests_sent;
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

void xiaotai_call_status(xiaotai_call_status_t *status)
{
#if CORE_DEVICE_CALL
    if (status) *status = s.status;
#else
    if (status) *status = (xiaotai_call_status_t){0};
#endif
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
