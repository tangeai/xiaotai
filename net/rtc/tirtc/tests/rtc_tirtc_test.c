// SPDX-License-Identifier: MIT
/* The TiRTC backend over a thin host fake of the package (tests/fake), under
 * the real session core: the start order (the connection count, TiRtcInit(),
 * the jitter buffer, the entry, the secret without its terminator, the client
 * id, TiRtcStart()), PCMA 8 kHz mono both ways, callbacks held in the ring until the
 * owner polls, error codes, refused inbound connections, a failed start, stop
 * and uninit done once only; the services (WHIP connect, the command channel
 * with its own ring, audio subscription). Built twice: with the fake's jitter-buffer call
 * and (FAKE_TIRTC_NO_JITTER) without it, as the official 2.6.3 package is. */
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fake_tirtc.h"
#include "xiaotai_os_host.h"
#ifndef XIAOTAI_RTC_EXTENDED_SDK
#define XIAOTAI_RTC_EXTENDED_SDK 0
#endif

#ifndef XIAOTAI_TIRTC_FIXED_AUDIO
#define XIAOTAI_TIRTC_FIXED_AUDIO 0
#endif

#include "xiaotai_mem_host.h"
#include "xiaotai/port/log.h"
#include "xiaotai/rtc_session.h"
#include "xiaotai/rtc_tirtc.h"

_Static_assert(XIAOTAI_RTC_TIRTC_OPUS_MAX == 1500U, "encoded packet budget");
_Static_assert(_Generic(((xiaotai_rtc_tirtc_config_t *)0)->opus_16k, bool: 1, default: 0),
               "the duplex opt-in is a flag");
_Static_assert(offsetof(xiaotai_rtc_tirtc_config_t, opus_16k) >=
                   offsetof(xiaotai_rtc_tirtc_config_t, video_pool) + sizeof(xiaotai_rtc_tirtc_video_pool_t),
               "keep prior configuration fields in place");

#if defined(XIAOTAI_TIRTC_HAS_JITTER)
#if (XIAOTAI_TIRTC_HAS_JITTER == 0)
#define TEST_EXPECT_JITTER 0
#elif (XIAOTAI_TIRTC_HAS_JITTER == 1)
#define TEST_EXPECT_JITTER 1
#else
#error "XIAOTAI_TIRTC_HAS_JITTER must be 0 or 1"
#endif
#elif defined(FAKE_TIRTC_NO_JITTER)
#define TEST_EXPECT_JITTER 0
#else
#define TEST_EXPECT_JITTER 1
#endif

static size_t queued_bytes;
static bool stop_on_query;
static bool fake_has_external_ram;
bool __wrap_xiaotai_mem_has_external(void) { return fake_has_external_ram; }
size_t TiRtcGetSendBufferUsed(tirtc_conn_t conn)
{
    (void)conn;
    if (stop_on_query) {
        stop_on_query = false;
        fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    }
    return queued_bytes;
}

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

#define CONN(n) ((tirtc_conn_t)(uintptr_t)(n))

static unsigned s_events[XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST + 1], s_wakes;
static uint8_t s_key_stream;
static xiaotai_rtc_end_t s_reason;
static size_t s_frame_size;
static xiaotai_rtc_media_t s_frame_media;
static xiaotai_rtc_frame_t s_frame;

static void observe(void *ctx, const xiaotai_rtc_session_event_t *event)
{
    (void)ctx;
    ++s_events[event->kind];
    if (event->kind == XIAOTAI_RTC_SESSION_EVENT_ENDED) s_reason = event->reason;
    if (event->kind == XIAOTAI_RTC_SESSION_EVENT_FRAME) {
        s_frame_size = event->size;
        s_frame_media = event->frame->media;
        s_frame = *event->frame;
    }
    if (event->kind == XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST) s_key_stream = event->stream;
}

static void wake(void *ctx)
{
    (void)ctx;
    ++s_wakes;
}

static const xiaotai_rtc_start_t options = {
    .device_id = "device", .device_secret = "secret", .endpoint = "http://entry.invalid", .links = 2};

static xiaotai_rtc_session_t s_session;

static void fresh(const xiaotai_rtc_tirtc_config_t *config)
{
    fake_tirtc_reset();
    memset(s_events, 0, sizeof s_events);
    s_wakes = 0;
    const xiaotai_rtc_session_config_t sc = {.backend = xiaotai_rtc_tirtc(config), .observer = observe};
    CHECK(xiaotai_rtc_session_init(&s_session, &sc) == XIAOTAI_OK);
}

static xiaotai_rtc_session_state_t state(void) { return xiaotai_rtc_session_state(&s_session); }

static void started(void)
{
    CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(state() == XIAOTAI_RTC_SESSION_STARTING); /* held until the owner polls */
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_READY);
}

static void stopped(void)
{
    CHECK(xiaotai_rtc_session_stop(&s_session) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_IDLE);
}

static void error_codes(void)
{
    static const struct {
        int code;
        xiaotai_err_t err;
        xiaotai_rtc_end_t end;
    } table[] = {
        {0, XIAOTAI_OK, XIAOTAI_RTC_END_NONE},
        {160, XIAOTAI_OK, XIAOTAI_RTC_END_FAILED}, /* bytes sent */
        {TIRTC_E_INVALID_PARAMETER, XIAOTAI_ERR_INVALID_ARG, XIAOTAI_RTC_END_FAILED},
        {TIRTC_E_NOT_INITIALIZED, XIAOTAI_ERR_INVALID_STATE, XIAOTAI_RTC_END_FAILED},
        {TIRTC_E_INVALID_HANDLE, XIAOTAI_ERR_INVALID_STATE, XIAOTAI_RTC_END_FAILED},
        {TIRTC_E_BUSY, XIAOTAI_ERR_BUSY, XIAOTAI_RTC_END_FAILED},
        {-3, XIAOTAI_FAIL, XIAOTAI_RTC_END_FAILED}, /* TIRTC_E_HTTP_RESET */
        {TIRTC_E_LACK_OF_RESOURCE, XIAOTAI_ERR_NO_MEM, XIAOTAI_RTC_END_FAILED},
        {TIRTC_E_HTTP_NOMEM, XIAOTAI_ERR_NO_MEM, XIAOTAI_RTC_END_FAILED},
        {TIRTC_E_TIMEOUTED, XIAOTAI_ERR_TIMEOUT, XIAOTAI_RTC_END_TIMEOUT},
        {TIRTC_E_HTTP_TIMEOUT, XIAOTAI_ERR_TIMEOUT, XIAOTAI_RTC_END_TIMEOUT},
        {TIRTC_E_CONN_TIMEOUTCLOSE, XIAOTAI_FAIL, XIAOTAI_RTC_END_TIMEOUT},
        {TIRTC_E_CONN_REMOTECLOSE, XIAOTAI_FAIL, XIAOTAI_RTC_END_REMOTE},
        {TIRTC_E_INVALID_LICENSE, XIAOTAI_ERR_NOT_ALLOWED, XIAOTAI_RTC_END_REFUSED},
        {TIRTC_E_NO_SECRET_KEY, XIAOTAI_ERR_NOT_ALLOWED, XIAOTAI_RTC_END_REFUSED},
        {TIRTC_E_CACHE_EXPIRED, XIAOTAI_ERR_NOT_ALLOWED, XIAOTAI_RTC_END_REFUSED},
        {TIRTC_E_SERVER_ERROR, XIAOTAI_FAIL, XIAOTAI_RTC_END_REFUSED},
        {TIRTC_E_UNEXPECTED_RESPONSE, XIAOTAI_ERR_INVALID_RESPONSE, XIAOTAI_RTC_END_FAILED},
        {TIRTC_E_CONN_OTHER_ERROR, XIAOTAI_FAIL, XIAOTAI_RTC_END_FAILED},
        {-1, XIAOTAI_FAIL, XIAOTAI_RTC_END_FAILED},
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; ++i) {
        CHECK(xiaotai_rtc_tirtc_err(table[i].code) == table[i].err);
        if (table[i].code <= 0) CHECK(xiaotai_rtc_tirtc_end(table[i].code) == table[i].end);
    }
}

/* Unsupported codecs must never fall through to a PCMA send. */
static void opt_in_failures(void)
{
    fake_tirtc_reset();
    const xiaotai_rtc_tirtc_config_t cfg = {.opus_16k = true};
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&cfg);
    const xiaotai_rtc_upcalls_t up = {0};
    int detail = 0;
#if XIAOTAI_RTC_EXTENDED_SDK
    xiaotai_mem_host_fail_nth(1);
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_ERR_NO_MEM);
    CHECK(!xiaotai_mem_host_fail_pending() && fake_tirtc.uninits == 1);
#else
    CHECK(!b.ops->caps(b.self)->opus_16k_duplex);
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_ERR_NOT_SUPPORTED);
    CHECK(!fake_tirtc.log[0]);
#endif
    xiaotai_rtc_tirtc_stats_t stats;
    xiaotai_rtc_tirtc_stats(&stats);
    CHECK(!stats.started && !stats.inited);
    (void)xiaotai_rtc_tirtc(NULL);
}

#if XIAOTAI_DEVICE_PLAYOUT
#define JITTER_LOG "jitter:0"
#define JITTER_ARG 0
#define JITTER_STATUS XIAOTAI_RTC_TIRTC_JITTER_UNKNOWN
#else
#define JITTER_LOG "jitter:1"
#define JITTER_ARG 1
#define JITTER_STATUS XIAOTAI_RTC_TIRTC_JITTER_ON
#endif

static void start_order(void)
{
    const xiaotai_rtc_tirtc_config_t config = {.wake = wake};
    fresh(&config);
    const xiaotai_rtc_backend_t backend = s_session.config.backend;
    CHECK(xiaotai_rtc_backend_valid(&backend) && backend.ops->cancel == NULL);
    const xiaotai_rtc_caps_t *caps = backend.ops->caps(backend.self);
    CHECK(!caps->opus_16k_duplex);
    CHECK(caps->alaw_16k_up_opus_16k_down == XIAOTAI_TIRTC_FIXED_AUDIO);
    CHECK(strcmp(caps->name, "tirtc 2.6.3") == 0 && caps->video && !caps->cancel_pending && caps->key_requests &&
          caps->video_codecs == (XIAOTAI_RTC_VIDEO_BIT(XIAOTAI_RTC_VIDEO_H264) | XIAOTAI_RTC_VIDEO_BIT(XIAOTAI_RTC_VIDEO_MJPEG)));

    /* Rejected before TiRTC is touched. */
    xiaotai_rtc_start_t bad = options;
    bad.device_secret = "";
    CHECK(xiaotai_rtc_session_start(&s_session, &bad) == XIAOTAI_ERR_INVALID_ARG && !fake_tirtc.log[0]);

    started();
    xiaotai_rtc_tirtc_stats_t st;
    xiaotai_rtc_tirtc_stats(&st);
    CHECK(strcmp(fake_tirtc.device, "device") == 0 && fake_tirtc.links == 2 && s_wakes == 1);
    CHECK(st.inited && st.started && st.queued == 1 && st.delivered == 1);
#if !TEST_EXPECT_JITTER
    CHECK(strcmp(fake_tirtc.log, "log:cb log:level opt:links init opt:endpoint opt:secret start") == 0);
    CHECK(fake_tirtc.jitter_arg == 0 && st.jitter == XIAOTAI_RTC_TIRTC_JITTER_ABSENT && st.jitter_detail == 0);
#else
    CHECK(strcmp(fake_tirtc.log, "log:cb log:level opt:links init " JITTER_LOG " opt:endpoint opt:secret start") == 0);
    CHECK(fake_tirtc.jitter_arg == JITTER_ARG && st.jitter == JITTER_STATUS && st.jitter_detail == 0);
#endif
    CHECK(fake_tirtc.log_cb != NULL && fake_tirtc.log_cb_calls == 1U && fake_tirtc.log_level_calls == 1U);
    CHECK(fake_tirtc.log_level >= 1 && fake_tirtc.log_level <= 4);
    /* A second start while started: refused, nothing called. */
    int detail = 0;
    fake_tirtc.log[0] = 0;
    CHECK(backend.ops->start(backend.self, &options, &s_session.upcalls, &detail) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(!fake_tirtc.log[0]);
    stopped();
}

static void one_call(void)
{
    fresh(NULL);
    started();
    CHECK(xiaotai_rtc_session_dial(&s_session, "peer", "token") == XIAOTAI_OK);
    CHECK(strcmp(fake_tirtc.peer, "peer") == 0 && strstr(fake_tirtc.log, "connect:token"));
    fake_tirtc.connect_cb(0, CONN(0x1234), fake_tirtc.connect_user);
    CHECK(state() == XIAOTAI_RTC_SESSION_DIALING && xiaotai_rtc_tirtc_poll() == 1);
    CHECK(state() == XIAOTAI_RTC_SESSION_TALKING);

    /* Out: PCMA 8 kHz mono whatever the caller asked. */
    uint8_t pcma[160];
    memset(pcma, 0xd5, sizeof pcma);
    const xiaotai_rtc_frame_t audio = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 1, .timestamp_ms = 40};
    CHECK(xiaotai_rtc_session_send(&s_session, &audio, pcma, sizeof pcma) == XIAOTAI_OK);
    CHECK(fake_tirtc.sent.media == TIRTC_AUDIO_ALAW && fake_tirtc.sent.flags == TIRTC_AUDIOSAMPLE_8K16B1C);
    CHECK(fake_tirtc.sent.length == 160 && fake_tirtc.sent.ts == 40 && fake_tirtc.sent.stream_id == 1);
    const xiaotai_rtc_frame_t data = {.media = XIAOTAI_RTC_MEDIA_DATA};
    CHECK(xiaotai_rtc_session_send(&s_session, &data, pcma, 4) == XIAOTAI_OK);
    CHECK(fake_tirtc.sent.media == TIRTC_MEDIA_MESSAGE && fake_tirtc.sent.length == 4);
    xiaotai_rtc_frame_t other = audio;
    const xiaotai_rtc_backend_t b = s_session.config.backend;
    int detail = 0;
    other.codec = XIAOTAI_RTC_AUDIO_OPUS_16K;
    CHECK(b.ops->send(b.self, 77, &other, pcma, sizeof pcma, &detail) == XIAOTAI_ERR_NOT_SUPPORTED);
    other.codec = XIAOTAI_RTC_AUDIO_ALAW_16K;
#if XIAOTAI_TIRTC_FIXED_AUDIO
    CHECK(b.ops->send(b.self, 77, &other, pcma, sizeof pcma, &detail) == XIAOTAI_ERR_INVALID_ARG);
#else
    CHECK(b.ops->send(b.self, 77, &other, pcma, sizeof pcma, &detail) == XIAOTAI_ERR_NOT_SUPPORTED);
#endif
    CHECK(fake_tirtc.sent.media == TIRTC_MEDIA_MESSAGE);
    /* Video: H.264 and JPEG with the key flag; no codec is not carried. */
    xiaotai_rtc_tirtc_stats_t vs0;
    xiaotai_rtc_tirtc_stats(&vs0);
    xiaotai_rtc_frame_t video = {.media = XIAOTAI_RTC_MEDIA_VIDEO, .stream = 2, .key = true, .timestamp_ms = 66,
                                 .codec = XIAOTAI_RTC_VIDEO_H264};
    CHECK(xiaotai_rtc_session_send(&s_session, &video, pcma, sizeof pcma) == XIAOTAI_OK);
    CHECK(fake_tirtc.sent.media == TIRTC_VIDEO_H264 && TIRTC_IS_KEY_FRAME(fake_tirtc.sent.flags) &&
          fake_tirtc.sent.length == sizeof pcma && fake_tirtc.sent.ts == 66 && fake_tirtc.sent.stream_id == 2);
    CHECK(strstr(fake_tirtc.log, "send:video") != NULL);
    video.codec = XIAOTAI_RTC_VIDEO_MJPEG;
    video.key = false;
    CHECK(xiaotai_rtc_session_send(&s_session, &video, pcma, 4) == XIAOTAI_OK);
    CHECK(fake_tirtc.sent.media == TIRTC_VIDEO_JPEG && !TIRTC_IS_KEY_FRAME(fake_tirtc.sent.flags));
    video.codec = XIAOTAI_RTC_VIDEO_NONE;
    CHECK(xiaotai_rtc_session_send(&s_session, &video, pcma, 4) == XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_rtc_tirtc_stats_t vs1;
    xiaotai_rtc_tirtc_stats(&vs1);
    CHECK(vs1.video_sent == vs0.video_sent + 2U);
    fake_tirtc.send_result = TIRTC_E_BUSY;
    CHECK(xiaotai_rtc_session_send(&s_session, &audio, pcma, sizeof pcma) == XIAOTAI_ERR_BUSY);
    fake_tirtc.send_result = -3;
    CHECK(xiaotai_rtc_session_send(&s_session, &audio, pcma, sizeof pcma) == XIAOTAI_ERR_BUSY);
    video.codec = XIAOTAI_RTC_VIDEO_MJPEG;
    CHECK(xiaotai_rtc_session_send(&s_session, &video, pcma, 4) == XIAOTAI_ERR_BUSY);
    CHECK(xiaotai_rtc_session_send(&s_session, &data, pcma, 4) == XIAOTAI_ERR_BUSY);
    detail = 0;
    CHECK(b.ops->send(b.self, 0x1234, &audio, pcma, sizeof pcma, &detail) == XIAOTAI_ERR_BUSY && detail == -3);
    fake_tirtc.send_result = 0;

    /* In: PCMA 8 kHz mono is handed on, anything else is dropped. */
    TIRTCFRAMEINFO fi = {.stream_id = 1, .media = TIRTC_AUDIO_ALAW, .flags = TIRTC_AUDIOSAMPLE_8K16B1C,
                         .ts = 20, .length = 160};
    fake_tirtc.cbs->on_audio(CONN(0x1234), &fi, pcma);
    fi.flags = TIRTC_AUDIOSAMPLE_16K16B1C;
    fake_tirtc.cbs->on_audio(CONN(0x1234), &fi, pcma);
    fi.flags = TIRTC_AUDIOSAMPLE_8K16B1C;
    fi.media = TIRTC_AUDIO_PCM;
    fake_tirtc.cbs->on_audio(CONN(0x1234), &fi, pcma);
    fi = (TIRTCFRAMEINFO){.media = TIRTC_MEDIA_MESSAGE, .length = XIAOTAI_RTC_TIRTC_FRAME_MAX + 1};
    uint8_t big[XIAOTAI_RTC_TIRTC_FRAME_MAX + 1] = {0};
    fake_tirtc.cbs->on_message(CONN(0x1234), &fi, big); /* too big for the ring */
    /* Received pictures: a small H.264 key frame comes up as VIDEO; a larger
     * one than the ring holds and an unknown kind are dropped. */
    fi = (TIRTCFRAMEINFO){.stream_id = 2, .media = TIRTC_VIDEO_H264, .flags = TIRTC_FRAME_FLAG_KEY_FRAME,
                          .ts = 80, .length = 32};
    fake_tirtc.cbs->on_video(CONN(0x1234), &fi, big);
    fi.length = XIAOTAI_RTC_TIRTC_FRAME_MAX + 1;
    fake_tirtc.cbs->on_video(CONN(0x1234), &fi, big);
    fi = (TIRTCFRAMEINFO){.media = 67, .length = 8};
    fake_tirtc.cbs->on_video(CONN(0x1234), &fi, big);
    /* Through the session's poll (the backend's poll op), as core/call drives it. */
    CHECK(xiaotai_rtc_session_needs_poll(&s_session));
    CHECK(xiaotai_rtc_session_poll(&s_session) == 2 && s_frame_size == 32 && s_frame_media == XIAOTAI_RTC_MEDIA_VIDEO);
    CHECK(s_frame.codec == XIAOTAI_RTC_VIDEO_H264 && s_frame.key && s_frame.timestamp_ms == 80);
    xiaotai_rtc_tirtc_stats_t st;
    xiaotai_rtc_tirtc_stats(&st);
    CHECK(st.audio_sent == 1 && st.audio_received == 1 && st.audio_rejected == 2 && st.dropped == 2);
    CHECK(st.video_received == vs1.video_received + 2U && st.video_rejected == vs1.video_rejected + 1U);

    video.codec = XIAOTAI_RTC_VIDEO_MJPEG;
    queued_bytes = 100U * 1024U - 16U;
    CHECK(xiaotai_rtc_session_send(&s_session, &video, pcma, 4) == XIAOTAI_ERR_BUSY);
    CHECK(xiaotai_rtc_session_send(&s_session, &audio, pcma, sizeof pcma) == XIAOTAI_OK);
    queued_bytes = 0;
    /* Only the detail distinguishes a peer hangup from the same generic
     * send error caused by a timeout or another transport failure. */
    const int errors[] = {TIRTC_E_CONN_TIMEOUTCLOSE, TIRTC_E_CONN_OTHER_ERROR, TIRTC_E_CONN_REMOTECLOSE};
    for (size_t i = 0; i < sizeof errors / sizeof *errors; ++i) {
        fake_tirtc.send_result = errors[i];
        const bool remote = errors[i] == TIRTC_E_CONN_REMOTECLOSE;
        CHECK(b.ops->send(b.self, 0x1234, &audio, pcma, sizeof pcma, &detail) == XIAOTAI_FAIL);
        CHECK(detail == errors[i] && (xiaotai_rtc_tirtc_end(detail) == XIAOTAI_RTC_END_REMOTE) == remote);
        CHECK(b.ops->send(b.self, 0x1234, &video, pcma, 4, &detail) == XIAOTAI_ERR_INVALID_STATE);
        CHECK(detail == errors[i] && (xiaotai_rtc_tirtc_end(detail) == XIAOTAI_RTC_END_REMOTE) == remote);
    }
    fake_tirtc.send_result = TIRTC_E_CONN_REMOTECLOSE;
    CHECK(xiaotai_rtc_session_send(&s_session, &video, pcma, 4) == XIAOTAI_ERR_INVALID_STATE);
    fake_tirtc.send_result = 0;

    /* Key frames: ours goes to TiRtcRequestKeyFrame(); the peer's comes up
     * through the ring as a KEY_REQUEST on its stream, never inline. */
    CHECK(xiaotai_rtc_session_request_key(&s_session, 2) == XIAOTAI_OK);
    CHECK(fake_tirtc.key_requests == 1 && fake_tirtc.key_stream == 2 && strstr(fake_tirtc.log, "request:key"));
    fake_tirtc.key_result = TIRTC_E_BUSY;
    CHECK(xiaotai_rtc_session_request_key(&s_session, 2) == XIAOTAI_ERR_BUSY && fake_tirtc.key_requests == 1);
    fake_tirtc.key_result = 0;
    fake_tirtc.cbs->on_request_key_frame(CONN(0x1234), 2);
    fake_tirtc.cbs->on_request_key_frame(CONN(0x777), 2); /* not the call's: stray */
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST] == 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 2 && s_events[XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST] == 1 && s_key_stream == 2);
    xiaotai_rtc_tirtc_stats(&st);
    CHECK(st.key_requests_out == 1 && st.key_requests_in == 2);

    /* The peer hangs up: the core releases, the close ends the call. */
    fake_tirtc.cbs->on_conn_error(CONN(0x1234), TIRTC_E_CONN_REMOTECLOSE);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && fake_tirtc.last_disconnect == CONN(0x1234));
    CHECK(state() == XIAOTAI_RTC_SESSION_HANGING_UP);
    fake_tirtc.cbs->on_disconnected(CONN(0x1234));
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_READY);
    CHECK(s_reason == XIAOTAI_RTC_END_REMOTE && s_events[XIAOTAI_RTC_SESSION_EVENT_ENDED] == 1);

    /* A connect that fails at once, and one whose answer is a timeout. */
    fake_tirtc.connect_result = TIRTC_E_CACHE_EXPIRED;
    CHECK(xiaotai_rtc_session_dial(&s_session, "peer", NULL) == XIAOTAI_ERR_NOT_ALLOWED);
    CHECK(state() == XIAOTAI_RTC_SESSION_READY && strstr(fake_tirtc.log, "connect:cached"));
    fake_tirtc.connect_result = 0;
    CHECK(xiaotai_rtc_session_dial(&s_session, "peer", "token") == XIAOTAI_OK);
    fake_tirtc.connect_cb(TIRTC_E_TIMEOUTED, NULL, fake_tirtc.connect_user);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_READY);
    CHECK(s_reason == XIAOTAI_RTC_END_TIMEOUT);

    /* Hang up while dialing: no cancel in TiRTC, the late answer is released. */
    CHECK(xiaotai_rtc_session_dial(&s_session, "peer", "token") == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_hangup(&s_session) == XIAOTAI_OK && state() == XIAOTAI_RTC_SESSION_DIALING);
    fake_tirtc.connect_cb(0, CONN(0x99), fake_tirtc.connect_user);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && fake_tirtc.last_disconnect == CONN(0x99));
    fake_tirtc.cbs->on_disconnected(CONN(0x99));
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_READY && s_reason == XIAOTAI_RTC_END_LOCAL);
    stopped();
}

static void inbound_and_overflow(void)
{
    fresh(NULL);
    started();
    xiaotai_rtc_session_stats_t before;
    xiaotai_rtc_session_stats(&s_session, &before);
    /* A peer opens a connection: released on the owner, its error and close never reach the core. */
    fake_tirtc.cbs->on_conn_accepted(CONN(0x77));
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && fake_tirtc.last_disconnect == CONN(0x77));
    fake_tirtc.cbs->on_conn_error(CONN(0x77), TIRTC_E_CONN_REMOTECLOSE);
    fake_tirtc.cbs->on_disconnected(CONN(0x77));
    CHECK(xiaotai_rtc_tirtc_poll() == 2);
    xiaotai_rtc_session_stats_t after;
    xiaotai_rtc_session_stats(&s_session, &after);
    CHECK(after.stray == before.stray && state() == XIAOTAI_RTC_SESSION_READY);

    /* More callbacks than the ring holds before a poll: the rest are counted, never block. */
    xiaotai_rtc_tirtc_stats_t st0, st1;
    xiaotai_rtc_tirtc_stats(&st0);
    const TIRTCFRAMEINFO fi = {.media = TIRTC_MEDIA_MESSAGE, .length = 1};
    uint8_t byte = 1;
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_QUEUE + 4; ++i) fake_tirtc.cbs->on_message(CONN(0x55), &fi, &byte);
    CHECK(xiaotai_rtc_tirtc_poll() == XIAOTAI_RTC_TIRTC_QUEUE);
    xiaotai_rtc_tirtc_stats(&st1);
    CHECK(st1.dropped - st0.dropped == 4 && st1.inbound_refused == 1);
    stopped();
}

static void failures_and_once_only(void)
{
    /* TiRTC refuses to start: uninit at once, the next start is clean. */
    fresh(NULL);
    fake_tirtc.start_result = TIRTC_E_INVALID_LICENSE;
    CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_ERR_NOT_ALLOWED);
    CHECK(state() == XIAOTAI_RTC_SESSION_IDLE && fake_tirtc.uninits == 1 && strstr(fake_tirtc.log, "start uninit"));
    xiaotai_rtc_tirtc_stats_t st;
    xiaotai_rtc_tirtc_stats(&st);
    CHECK(!st.inited && !st.started);
    fake_tirtc.start_result = 0;
    fake_tirtc.init_result = TIRTC_E_LACK_OF_RESOURCE;
    CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_ERR_NO_MEM && fake_tirtc.uninits == 1);
    fake_tirtc.init_result = 0;
#if TEST_EXPECT_JITTER
    fake_tirtc.log[0] = 0;
    fake_tirtc.jitter_result = TIRTC_E_INTERNAL_ERROR; /* the call is there and fails: not started */
    CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_FAIL && fake_tirtc.uninits == 2);
    CHECK(strcmp(fake_tirtc.log, "log:cb log:level opt:links init " JITTER_LOG " uninit") == 0);
    xiaotai_rtc_tirtc_stats(&st);
    CHECK(!st.inited && !st.started && st.jitter == XIAOTAI_RTC_TIRTC_JITTER_FAILED &&
          st.jitter_detail == TIRTC_E_INTERNAL_ERROR);
    fake_tirtc.jitter_result = 0;
#endif
    started();

    /* Stop and uninit happen once whatever is called twice. */
    const xiaotai_rtc_backend_t backend = s_session.config.backend;
    int detail = 0;
    CHECK(xiaotai_rtc_session_stop(&s_session) == XIAOTAI_OK && fake_tirtc.stops == 1);
    CHECK(backend.ops->stop(backend.self, &detail) == XIAOTAI_ERR_INVALID_STATE && fake_tirtc.stops == 1);
    const unsigned uninits = fake_tirtc.uninits;
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_IDLE);
    CHECK(fake_tirtc.uninits == uninits + 1);
    backend.ops->uninit(backend.self);
    backend.ops->uninit(backend.self);
    CHECK(fake_tirtc.uninits == uninits + 1);
    CHECK(backend.ops->stop(backend.self, &detail) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(backend.ops->connect(backend.self, "peer", NULL, 1, &detail) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(backend.ops->disconnect(backend.self, 5, &detail) == XIAOTAI_ERR_INVALID_STATE);
    /* A late callback after uninit reaches nobody. */
    fake_tirtc.cbs->on_conn_error(CONN(0x1), TIRTC_E_CONN_REMOTECLOSE);
    CHECK(xiaotai_rtc_tirtc_poll() == 0);

    /* Stop refused by TiRTC: the session stays ready and can stop again. */
    fresh(NULL);
    started();
    fake_tirtc.stop_result = TIRTC_E_INTERNAL_ERROR;
    CHECK(xiaotai_rtc_session_stop(&s_session) == XIAOTAI_FAIL && state() == XIAOTAI_RTC_SESSION_READY);
    fake_tirtc.stop_result = 0;
    stopped();
}

/* The SDK can finish before the next owner poll. Draining earlier events
 * must not authorize new work against the defunct stack. */
static void stopped_before_poll(void)
{
    fresh(NULL);
    started();
    CHECK(xiaotai_rtc_session_dial(&s_session, "peer", "token") == XIAOTAI_OK);
    fake_tirtc.connect_cb(0, CONN(77), fake_tirtc.connect_user);
    CHECK(xiaotai_rtc_session_poll(&s_session) == 1 && state() == XIAOTAI_RTC_SESSION_TALKING);
    const xiaotai_rtc_backend_t b = s_session.config.backend;
    const xiaotai_rtc_frame_t audio = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 1};
    uint8_t data[160] = {0};
    const TIRTCFRAMEINFO fi = {.media = TIRTC_AUDIO_ALAW, .flags = TIRTC_AUDIOSAMPLE_8K16B1C,
                                .stream_id = 1, .length = sizeof data};
    fake_tirtc.cbs->on_audio(CONN(77), &fi, data);
    fake_tirtc.cbs->on_conn_accepted(CONN(88)); /* normally refused via disconnect */
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(state() == XIAOTAI_RTC_SESSION_TALKING && !fake_tirtc.uninits);
    CHECK(xiaotai_rtc_session_send(&s_session, &audio, data, sizeof data) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_rtc_session_request_key(&s_session, 2) == XIAOTAI_ERR_INVALID_STATE);
    int detail = 42;
    CHECK(b.ops->disconnect(b.self, 77, &detail) == XIAOTAI_ERR_INVALID_STATE && detail == 0);
    CHECK(xiaotai_rtc_session_poll(&s_session) == 3 && state() == XIAOTAI_RTC_SESSION_IDLE);
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_FRAME] == 1 && s_events[XIAOTAI_RTC_SESSION_EVENT_ENDED] == 1);
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_STOPPED] == 1 && fake_tirtc.uninits == 1);
    CHECK(!fake_tirtc.sends && !fake_tirtc.key_requests && !fake_tirtc.disconnects);
    CHECK(xiaotai_rtc_session_poll(&s_session) == 0);
}

static void stop_admission(void)
{
    fake_tirtc_reset();
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(NULL);
    const xiaotai_rtc_upcalls_t up = {0};
    const xiaotai_rtc_frame_t audio = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 1};
    uint8_t bytes[160] = {0};
    int detail;
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(b.ops->poll(b.self) == 1);
    fake_tirtc.stop_result = TIRTC_E_BUSY;
    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_ERR_BUSY && detail == TIRTC_E_BUSY);
    CHECK(b.ops->send(b.self, 77, &audio, bytes, sizeof bytes, &detail) == XIAOTAI_OK);
    fake_tirtc.stop_result = 0;
    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_OK);
    for (unsigned confirmed = 0; confirmed < 2; ++confirmed) {
        if (confirmed) fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
        CHECK(b.ops->send(b.self, 77, &audio, bytes, sizeof bytes, &detail) == XIAOTAI_ERR_INVALID_STATE);
        CHECK(b.ops->request_key(b.self, 77, 2, &detail) == XIAOTAI_ERR_INVALID_STATE);
        CHECK(b.ops->connect(b.self, "peer", NULL, 1, &detail) == XIAOTAI_ERR_INVALID_STATE);
        CHECK(b.ops->connect_service(b.self, "svc", "token", 2, &detail) == XIAOTAI_ERR_INVALID_STATE);
        CHECK(!fake_tirtc.connect_cb);
        CHECK(b.ops->command(b.self, 77, 1, bytes, 1, &detail) == XIAOTAI_ERR_INVALID_STATE);
        CHECK(b.ops->subscribe_audio(b.self, 77, 1, true, &detail) == XIAOTAI_ERR_INVALID_STATE);
        CHECK(b.ops->subscribe_video(b.self, 77, 2, false, &detail) == XIAOTAI_ERR_INVALID_STATE);
        CHECK(!fake_tirtc.commands && !fake_tirtc.subscribes && !fake_tirtc.key_requests);
        CHECK(fake_tirtc.sends == 1 && fake_tirtc.stops == 1 && !fake_tirtc.uninits);
        if (!confirmed) CHECK(b.ops->disconnect(b.self, 88, &detail) == XIAOTAI_OK);
    }
    CHECK(b.ops->poll(b.self) == 1);
    CHECK(b.ops->disconnect(b.self, 77, &detail) == XIAOTAI_ERR_INVALID_STATE && fake_tirtc.disconnects == 1);
    b.ops->uninit(b.self);
    CHECK(fake_tirtc.uninits == 1);

    /* Stop during the advisory buffer query must also prevent the second SDK call. */
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(b.ops->poll(b.self) == 1);
    CHECK(b.ops->send(b.self, 99, &audio, bytes, sizeof bytes, &detail) == XIAOTAI_OK);
    const xiaotai_rtc_frame_t video = {.media = XIAOTAI_RTC_MEDIA_VIDEO, .codec = XIAOTAI_RTC_VIDEO_H264};
    stop_on_query = true;
    CHECK(b.ops->send(b.self, 99, &video, bytes, sizeof bytes, &detail) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(!stop_on_query && fake_tirtc.sends == 2 && b.ops->poll(b.self) == 1);
    b.ops->uninit(b.self);
    CHECK(fake_tirtc.uninits == 2);
}

static void jitter_policy_and_probe(void)
{
    fresh(NULL);
    xiaotai_rtc_tirtc_probe_t probe;
    CHECK(xiaotai_rtc_tirtc_probe(NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_rtc_tirtc_probe(&probe) == XIAOTAI_OK && strcmp(probe.version, "2.6.3-fake") == 0);
#if !TEST_EXPECT_JITTER
    CHECK(strcmp(fake_tirtc.log, "log:cb log:level init uninit") == 0 && probe.jitter == XIAOTAI_RTC_TIRTC_JITTER_ABSENT &&
          probe.jitter_detail == 0 && fake_tirtc.jitter_arg == 0);
    /* Required but absent: refused before TiRtcStart(), nothing left running. */
    const xiaotai_rtc_tirtc_config_t strict = {.require_jitter_buffer = true};
    fresh(&strict);
#if XIAOTAI_DEVICE_PLAYOUT
    started();
    stopped();
#else
    CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_ERR_NOT_SUPPORTED);
    CHECK(strcmp(fake_tirtc.log, "log:cb log:level opt:links init uninit") == 0);
    xiaotai_rtc_tirtc_stats_t st;
    xiaotai_rtc_tirtc_stats(&st);
    CHECK(!st.inited && !st.started && st.jitter == XIAOTAI_RTC_TIRTC_JITTER_ABSENT && st.jitter_detail == 0);
#endif
#else
    CHECK(strcmp(fake_tirtc.log, "log:cb log:level init " JITTER_LOG " uninit") == 0 && probe.jitter == JITTER_STATUS &&
          probe.jitter_detail == 0);
    const xiaotai_rtc_tirtc_config_t strict = {.require_jitter_buffer = true};
    fresh(&strict);
    started();
    CHECK(xiaotai_rtc_tirtc_probe(&probe) == XIAOTAI_ERR_INVALID_STATE); /* not while started */
    stopped();
#endif
    fake_tirtc.init_result = TIRTC_E_LACK_OF_RESOURCE;
    CHECK(xiaotai_rtc_tirtc_probe(&probe) == XIAOTAI_ERR_NO_MEM && probe.init_detail == TIRTC_E_LACK_OF_RESOURCE);
}

/* Services straight on the backend: a WHIP connect to an agent, commands both
 * ways through their own ring (after the events of the same poll), an audio
 * subscription; an oversize command is dropped and counted. */
static uint32_t s_svc_request, s_cmd_word;
static xiaotai_rtc_conn_t s_svc_conn, s_cmd_conn;
static size_t s_cmd_size;
static char s_cmd_text[64];
static unsigned s_svc_order, s_cmd_order, s_order;

static void svc_connected(void *ctx, uint32_t request, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    (void)ctx;
    (void)reason;
    (void)detail;
    s_svc_request = request;
    s_svc_conn = conn;
    s_svc_order = ++s_order;
}

static void svc_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
    (void)ctx;
    s_cmd_conn = conn;
    s_cmd_word = word;
    s_cmd_size = size;
    memcpy(s_cmd_text, data, size < sizeof s_cmd_text - 1U ? size : sizeof s_cmd_text - 1U);
    s_cmd_text[size < sizeof s_cmd_text - 1U ? size : sizeof s_cmd_text - 1U] = '\0';
    s_cmd_order = ++s_order;
}

static void services(void)
{
    fake_tirtc_reset();
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(NULL);
    CHECK(b.ops->caps(b.self)->services && b.ops->connect_service && b.ops->command && b.ops->subscribe_audio);
    int detail = 0;
    CHECK(b.ops->connect_service(b.self, "agent", "bearer", 7, &detail) == XIAOTAI_ERR_INVALID_STATE);
    const xiaotai_rtc_upcalls_t up = {.on_connected = svc_connected, .on_command = svc_command};
    xiaotai_rtc_start_t with_client = options;
    with_client.client_id = "client-7";
    CHECK(b.ops->start(b.self, &with_client, &up, &detail) == XIAOTAI_OK);
    CHECK(strstr(fake_tirtc.log, "opt:endpoint opt:secret opt:client start") &&
          fake_tirtc.endpoint_length == strlen(options.endpoint) &&
          fake_tirtc.secret_length == strlen(options.device_secret) &&
          fake_tirtc.client_id_length == strlen(with_client.client_id));
    CHECK(b.ops->connect_service(b.self, "agent", "", 7, &detail) == XIAOTAI_ERR_INVALID_ARG);
    fake_tirtc.whip_result = -3; /* TIRTC_E_HTTP_RESET must not be misclassified as BUSY */
    CHECK(b.ops->connect_service(b.self, "agent", "bearer", 7, &detail) == XIAOTAI_FAIL && detail == -3);
    fake_tirtc.whip_result = 0;
    CHECK(b.ops->connect_service(b.self, "agent", "bearer", 7, &detail) == XIAOTAI_OK);
    CHECK(strcmp(fake_tirtc.service, "agent") == 0 && strstr(fake_tirtc.log, "whip"));
    /* The connection and a command at once: the connection comes first. */
    fake_tirtc.connect_cb(0, CONN(42), fake_tirtc.connect_user);
    static const char reply[] = "{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"result\":{}}";
    fake_tirtc.cbs->on_command(CONN(42), 0x2101U, reply, (uint32_t)strlen(reply));
    CHECK(s_svc_conn == 0 && s_cmd_conn == 0); /* held in the rings */
    CHECK(xiaotai_rtc_tirtc_poll() == 2);
    CHECK(s_svc_request == 7 && s_svc_conn == 42 && s_svc_order < s_cmd_order);
    CHECK(s_cmd_conn == 42 && s_cmd_word == 0x2101U && s_cmd_size == strlen(reply) && !strcmp(s_cmd_text, reply));
    /* Out: a command and a subscription. */
    static const uint8_t hello[] = "{\"method\":\"start_session\"}";
    CHECK(b.ops->command(b.self, 42, 0x2100U, hello, sizeof hello - 1U, &detail) == XIAOTAI_OK);
    CHECK(fake_tirtc.command_word == 0x2100U && fake_tirtc.command_size == sizeof hello - 1U &&
          !memcmp(fake_tirtc.command_data, hello, sizeof hello - 1U));
    CHECK(b.ops->command(b.self, 0, 0x2100U, hello, 3, &detail) == XIAOTAI_ERR_INVALID_ARG);
    fake_tirtc.command_result = TIRTC_E_BUSY;
    CHECK(b.ops->command(b.self, 42, 0x2100U, hello, 3, &detail) == XIAOTAI_ERR_BUSY && detail == TIRTC_E_BUSY);
    fake_tirtc.command_result = 0;
    CHECK(b.ops->subscribe_audio(b.self, 42, 1, true, &detail) == XIAOTAI_OK && fake_tirtc.subscribe_stream == 1 &&
          fake_tirtc.subscribe_on == 1);
    CHECK(b.ops->subscribe_audio(b.self, 42, 1, false, &detail) == XIAOTAI_OK && fake_tirtc.subscribe_on == 0);
    /* Too long, and more than the ring holds: dropped, counted. */
    static uint8_t big[XIAOTAI_RTC_TIRTC_COMMAND_MAX + 1U];
    fake_tirtc.cbs->on_command(CONN(42), 0x2101U, big, sizeof big);
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_COMMAND_QUEUE + 2U; ++i)
        fake_tirtc.cbs->on_command(CONN(42), 0x2101U, reply, 4);
    xiaotai_rtc_tirtc_stats_t st;
    xiaotai_rtc_tirtc_stats(&st);
    CHECK(st.commands_received == 1U + XIAOTAI_RTC_TIRTC_COMMAND_QUEUE && st.commands_dropped == 3U);
    CHECK(st.commands_sent == 1U && st.subscribes == 2U);
    CHECK(xiaotai_rtc_tirtc_poll() == XIAOTAI_RTC_TIRTC_COMMAND_QUEUE && s_cmd_size == 4U);
    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    (void)xiaotai_rtc_tirtc_poll();
    b.ops->uninit(b.self);
}

/* A peer's connection, accepted when configured (a callee answering the call
 * this device placed), refused otherwise. */
static xiaotai_rtc_conn_t s_inbound;
static void svc_inbound(void *ctx, xiaotai_rtc_conn_t conn)
{
    (void)ctx;
    s_inbound = conn;
}

static void inbound_accepted(void)
{
    fake_tirtc_reset();
    const xiaotai_rtc_tirtc_config_t config = {.accept_inbound = true};
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&config);
    int detail = 0;
    const xiaotai_rtc_upcalls_t up = {.on_inbound = svc_inbound};
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_conn_accepted(CONN(77));
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && s_inbound == 77 && fake_tirtc.disconnects == 0);
    CHECK(b.ops->disconnect(b.self, 77, &detail) == XIAOTAI_OK && fake_tirtc.disconnects == 1);
    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    (void)xiaotai_rtc_tirtc_poll();
    b.ops->uninit(b.self);
    (void)xiaotai_rtc_tirtc(NULL); /* back to refusing for later users */
}

/* The live view, as the resident device runs it (being viewed): a viewer
 * opens the connection to this device; the device subscribes the viewer's
 * voice on 10, sends the camera's H.264 on 11 and its voice on 10, answers
 * the viewer's key-frame request, and on the viewer's end command and close
 * releases the link and stops. */
static struct {
    xiaotai_rtc_conn_t conn;
    unsigned keys, commands, ended, closed;
    uint8_t key_stream;
} s_view;
static void view_inbound(void *ctx, xiaotai_rtc_conn_t conn)
{
    (void)ctx;
    s_view.conn = conn;
}
static void view_key(void *ctx, xiaotai_rtc_conn_t conn, uint8_t stream)
{
    (void)ctx;
    if (conn == s_view.conn) {
        ++s_view.keys;
        s_view.key_stream = stream;
    }
}
static void view_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
    (void)ctx;
    (void)data;
    (void)size;
    if (conn == s_view.conn && word == 0x2001U) ++s_view.commands; /* the end command of calls and views */
}
static void view_ended(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    (void)ctx;
    (void)reason;
    (void)detail;
    if (conn == s_view.conn) ++s_view.ended;
}
static void view_closed(void *ctx, xiaotai_rtc_conn_t conn)
{
    (void)ctx;
    if (conn == s_view.conn) ++s_view.closed;
}

static unsigned subscriptions, pictures;
static void subscription(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_media_t media, uint8_t stream, bool remote,
                         bool on)
{
    (void)ctx;
    CHECK(conn == 0x51 && on);
    if (media == XIAOTAI_RTC_MEDIA_AUDIO) return;
    CHECK(stream == 11 && remote == (subscriptions != 0));
    ++subscriptions;
}
static void picture_received(void *ctx, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame, const uint8_t *bytes,
                             size_t size)
{
    (void)ctx;
    CHECK(conn == 0x51 && frame->media == XIAOTAI_RTC_MEDIA_VIDEO && size == 1024);
    CHECK(bytes[0] == 42 && bytes[1023] == 19);
    ++pictures;
}
static void live_view(void)
{
    fake_tirtc_reset();
    memset(&s_view, 0, sizeof s_view);
    uint8_t pool[1024];
    const xiaotai_rtc_tirtc_config_t config = {.accept_inbound = true, .video_pool = {pool, 1, sizeof pool}};
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&config);
    int detail = 0;
    const xiaotai_rtc_upcalls_t up = {.on_subscription = subscription,
                                      .on_frame = picture_received,
                                      .on_inbound = view_inbound,
                                      .on_key_request = view_key,
                                      .on_command = view_command,
                                      .on_ended = view_ended,
                                      .on_closed = view_closed};
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    (void)xiaotai_rtc_tirtc_poll();
    /* Nobody sends anything before a viewer is in. */
    CHECK(fake_tirtc.sends == 0);
    fake_tirtc.cbs->on_conn_accepted(CONN(0x51));
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && s_view.conn == 0x51 && fake_tirtc.disconnects == 0);
    CHECK(b.ops->subscribe_audio(b.self, s_view.conn, 10, true, &detail) == XIAOTAI_OK &&
          fake_tirtc.subscribe_stream == 10 && fake_tirtc.subscribe_on == 1);
    xiaotai_rtc_tirtc_stats_t st0, st1;
    xiaotai_rtc_tirtc_stats(&st0);
    CHECK(b.ops->subscribe_video && !b.ops->reject_service);
    CHECK(!b.ops->subscribe_video(b.self, s_view.conn, 11, true, &detail));
    CHECK(subscriptions == 1 && !fake_tirtc.cbs->on_subscribe_video(CONN(0x51), 11));
    CHECK(subscriptions == 1 && xiaotai_rtc_tirtc_poll() == 1 && subscriptions == 2);
    uint8_t large[1025] = {42};
    large[1023] = 19;
    TIRTCFRAMEINFO picture = {.media = TIRTC_VIDEO_H264, .length = 1024};
    fake_tirtc.cbs->on_video(CONN(0x51), &picture, large);
    fake_tirtc.cbs->on_video(CONN(0x51), &picture, large);
    picture.length++;
    fake_tirtc.cbs->on_video(CONN(0x51), &picture, large);
    large[1023] = 0;
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && pictures == 1 && pool[0] == 42);
    large[1023] = 19;
    xiaotai_rtc_tirtc_stats(&st1);
    CHECK(st1.dropped == st0.dropped + 2);
    picture.length--;
    fake_tirtc.cbs->on_video(CONN(0x51), &picture, large);
    CHECK(xiaotai_rtc_tirtc_poll() == 1);
    /* Up: a key frame first, then a delta; the voice beside it. */
    uint8_t nal[1024];
    memset(nal, 0x41, sizeof nal);
    xiaotai_rtc_frame_t video = {.media = XIAOTAI_RTC_MEDIA_VIDEO, .stream = 11, .key = true, .timestamp_ms = 0,
                                 .codec = XIAOTAI_RTC_VIDEO_H264};
    CHECK(b.ops->send(b.self, s_view.conn, &video, nal, sizeof nal, &detail) == XIAOTAI_OK);
    CHECK(fake_tirtc.sent.media == TIRTC_VIDEO_H264 && fake_tirtc.sent.stream_id == 11 &&
          TIRTC_IS_KEY_FRAME(fake_tirtc.sent.flags));
    video.key = false;
    video.timestamp_ms = 66;
    CHECK(b.ops->send(b.self, s_view.conn, &video, nal, 32, &detail) == XIAOTAI_OK &&
          !TIRTC_IS_KEY_FRAME(fake_tirtc.sent.flags));
    uint8_t pcma[160];
    memset(pcma, 0xd5, sizeof pcma);
    const xiaotai_rtc_frame_t voice = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 10, .timestamp_ms = 20};
    CHECK(b.ops->send(b.self, s_view.conn, &voice, pcma, sizeof pcma, &detail) == XIAOTAI_OK);
    CHECK(fake_tirtc.sent.media == TIRTC_AUDIO_ALAW && fake_tirtc.sent.stream_id == 10);
    xiaotai_rtc_tirtc_stats(&st1);
    CHECK(st1.video_sent == st0.video_sent + 2U && st1.audio_sent == st0.audio_sent + 1U);
    /* The viewer lost the picture: its request comes up for stream 11. */
    fake_tirtc.cbs->on_request_key_frame(CONN(0x51), 11);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && s_view.keys == 1 && s_view.key_stream == 11);
    /* The viewer leaves: its end command, then its close. */
    static const uint8_t END[] = "{}";
    fake_tirtc.cbs->on_command(CONN(0x51), 0x2001U, END, 2);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && s_view.commands == 1);
    fake_tirtc.cbs->on_conn_error(CONN(0x51), TIRTC_E_CONN_REMOTECLOSE);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && s_view.ended == 1);
    CHECK(b.ops->disconnect(b.self, s_view.conn, &detail) == XIAOTAI_OK && fake_tirtc.disconnects == 1);
    fake_tirtc.cbs->on_disconnected(CONN(0x51));
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && s_view.closed == 1);
    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    (void)xiaotai_rtc_tirtc_poll();
    b.ops->uninit(b.self);
    (void)xiaotai_rtc_tirtc(NULL);
}

/* Refill from the upcall so the producer never outruns ring capacity.
 * Number each item to catch duplicates and gaps across poll boundaries. */
typedef struct {
    unsigned seen, total;
} refill_t;

static void refill_key(void *ctx, xiaotai_rtc_conn_t conn, uint8_t stream)
{
    refill_t *r = ctx;
    CHECK(stream == r->seen);
    if (++r->seen < r->total) fake_tirtc.cbs->on_request_key_frame(CONN(conn), r->seen);
}

static void refill_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
    refill_t *r = ctx;
    CHECK(word == r->seen && size == 1 && data[0] == 42);
    if (++r->seen < r->total) fake_tirtc.cbs->on_command(CONN(conn), r->seen, data, size);
}

static void refill_subscription(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_media_t media, uint8_t stream,
                                bool remote, bool on)
{
    refill_t *r = ctx;
    CHECK(stream == r->seen && media == XIAOTAI_RTC_MEDIA_AUDIO && remote && on);
    if (++r->seen < r->total) CHECK(!fake_tirtc.cbs->on_subscribe_audio(CONN(conn), r->seen));
}

static void bounded_refill(bool opus)
{
    fake_tirtc_reset();
    const xiaotai_rtc_tirtc_config_t cfg = {.wake = wake, .opus_16k = opus};
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&cfg);
    refill_t r = {0};
    const xiaotai_rtc_upcalls_t up = {.ctx = &r, .on_key_request = refill_key,
                                      .on_command = refill_command, .on_subscription = refill_subscription};
    int detail;
    CHECK(!b.ops->start(b.self, &options, &up, &detail));
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(b.ops->poll(b.self) == 1U);

    xiaotai_rtc_tirtc_stats_t before, after;
    xiaotai_rtc_tirtc_stats(&before);
    const unsigned ordered = XIAOTAI_RTC_TIRTC_QUEUE + XIAOTAI_RTC_TIRTC_COMMAND_QUEUE;
    const unsigned limits[] = {opus || XIAOTAI_TIRTC_FIXED_AUDIO ? ordered : XIAOTAI_RTC_TIRTC_QUEUE,
                               opus || XIAOTAI_TIRTC_FIXED_AUDIO ? ordered : XIAOTAI_RTC_TIRTC_COMMAND_QUEUE, 16U};
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned batch = limits[i];
        r = (refill_t){.total = 2U * batch + 1U};
        const uint8_t byte = 42;
        if (i == 0) fake_tirtc.cbs->on_request_key_frame(CONN(42), 0);
        else if (i == 1) fake_tirtc.cbs->on_command(CONN(42), 0, &byte, 1);
        else CHECK(!fake_tirtc.cbs->on_subscribe_audio(CONN(42), 0));
        for (unsigned pass = 1; pass <= 2; ++pass) {
            s_wakes = 0;
            const unsigned count = b.ops->poll(b.self);
            if (count != batch) fprintf(stderr, "ring=%u poll=%u expected=%u\n", i, count, batch);
            CHECK(count == batch);
            CHECK(r.seen == pass * batch);
            CHECK(s_wakes == batch + 1U); /* Producer wakes plus immediate owner re-arm. */
        }
        s_wakes = 0;
        CHECK(b.ops->poll(b.self) == 1U && r.seen == r.total);
        CHECK(!b.ops->poll(b.self) && !s_wakes);
    }
    xiaotai_rtc_tirtc_stats(&after);
    CHECK(after.dropped == before.dropped && after.commands_dropped == before.commands_dropped);
    CHECK(!b.ops->stop(b.self, &detail));
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(b.ops->poll(b.self) == 1U);
    b.ops->uninit(b.self);
}

static void stopped_when_full(void)
{
    fresh(&(xiaotai_rtc_tirtc_config_t){.wake = wake});
    started();
    CHECK(xiaotai_rtc_session_stop(&s_session) == XIAOTAI_OK);
    const TIRTCFRAMEINFO fi = {.media = TIRTC_MEDIA_MESSAGE, .length = 1};
    uint8_t byte = 1;
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_QUEUE; ++i)
        fake_tirtc.cbs->on_message(CONN(0x55), &fi, &byte);
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_COMMAND_QUEUE; ++i)
        fake_tirtc.cbs->on_command(CONN(42), i, &byte, 1);
    const unsigned wakes = s_wakes;
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    const unsigned delivered = xiaotai_rtc_tirtc_poll();
    CHECK(state() == XIAOTAI_RTC_SESSION_IDLE);
    CHECK(delivered == XIAOTAI_RTC_TIRTC_QUEUE + XIAOTAI_RTC_TIRTC_COMMAND_QUEUE + 1U && s_wakes > wakes);
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_STOPPED] == 1 && fake_tirtc.uninits == 1);
}

/* Hold both producers inside their wake callbacks. The owner can consume
 * their publications, but must not return the wake context to the caller. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static unsigned held, rearmed;
static bool release_wakes;
static pthread_t owner;

static void hold_wake(void *ctx)
{
    CHECK(ctx == &held);
    pthread_mutex_lock(&lock);
    if (pthread_equal(owner, pthread_self())) {
        ++rearmed;
    } else {
        ++held;
        pthread_cond_broadcast(&changed);
        while (!release_wakes) pthread_cond_wait(&changed, &lock);
    }
    pthread_mutex_unlock(&lock);
}

static void *produce(void *command)
{
    if (command)
        fake_tirtc.cbs->on_command(CONN(42), 17, "hello", 5);
    else
        fake_tirtc.cbs->on_request_key_frame(CONN(42), 0);
    return NULL;
}

static unsigned terminals, drained_commands;
static void drain_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
    (void)ctx;
    CHECK(conn == 42 && word == 17 && size == 5 && !memcmp(data, "hello", size));
    ++drained_commands;
}

static void terminal(void *ctx, xiaotai_rtc_system_t event, int detail)
{
    (void)detail;
    if (event != XIAOTAI_RTC_SYSTEM_STOPPED) return;
    const xiaotai_rtc_backend_t *b = ctx;
    CHECK(drained_commands == 1);
    ++terminals;
    CHECK(xiaotai_rtc_tirtc_poll() == 0);
    b->ops->uninit(b->self);
}

static void producers_during_stop(void)
{
    fake_tirtc_reset();
    owner = pthread_self();
    const xiaotai_rtc_tirtc_config_t config = {.wake = hold_wake, .wake_ctx = &held};
    xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&config);
    const xiaotai_rtc_upcalls_t up = {.ctx = &b, .on_command = drain_command, .on_system = terminal};
    int detail;
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_OK);
    pthread_t event, command;
    CHECK(!pthread_create(&event, NULL, produce, NULL));
    CHECK(!pthread_create(&command, NULL, produce, &b));
    pthread_mutex_lock(&lock);
    while (held != 2) pthread_cond_wait(&changed, &lock);
    pthread_mutex_unlock(&lock);

    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    fake_tirtc.cbs->on_command(CONN(42), 99, "late", 4);
    fake_tirtc.cbs->on_request_key_frame(CONN(42), 1);
    CHECK(rearmed == 1);
    CHECK(xiaotai_rtc_tirtc_poll() == 2 && rearmed == 2 && terminals == 0);
    b.ops->uninit(b.self);
    CHECK(!fake_tirtc.uninits);
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_ERR_INVALID_STATE);
    pthread_mutex_lock(&lock);
    release_wakes = true;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    CHECK(!pthread_join(event, NULL) && !pthread_join(command, NULL));
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && terminals == 1 && fake_tirtc.uninits == 1);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 0 && rearmed == 2);
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_tirtc_poll() == 0);
    /* An unsolicited stop on the new run is real, even before STARTED. */
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && terminals == 2 && fake_tirtc.uninits == 2);
}

#ifdef TIRTC_TEST_WRAP
/* Extra GNU ld pass: --wrap=TiRtcStop --wrap=memcpy -fno-builtin-memcpy.
 * Suspend the first writer of each ring between reservation and publication. */
static bool inline_stop, reject_once;
static unsigned reservation;
int __real_TiRtcStop(void);
int __wrap_TiRtcStop(void)
{
    if (reject_once) {
        reject_once = false;
        return TIRTC_E_BUSY;
    }
    int result = __real_TiRtcStop();
    if (!result && inline_stop) fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    return result;
}

void *__real_memcpy(void *dst, const void *src, size_t size);
void *__wrap_memcpy(void *dst, const void *src, size_t size)
{
    if (reservation == 1) {
        reservation = 2;
        fake_tirtc.cbs->on_command(CONN(42), 17, "hello", 5);
        CHECK(reservation == 3 && xiaotai_rtc_tirtc_poll() == 1 && !fake_tirtc.uninits);
    } else if (reservation == 2) {
        reservation = 3;
        CHECK(xiaotai_rtc_session_stop(&s_session) == XIAOTAI_OK);
        CHECK(xiaotai_rtc_tirtc_poll() == 0 && !fake_tirtc.uninits);
    }
    return __real_memcpy(dst, src, size);
}

static void stop_while_reserved(void)
{
    fresh(NULL);
    started();
    inline_stop = true;
    reservation = 1;
    fake_tirtc.cbs->on_request_key_frame(CONN(42), 0);
    CHECK(reservation == 3 && state() == XIAOTAI_RTC_SESSION_STOPPING);
    CHECK(xiaotai_rtc_tirtc_poll() == 2 && state() == XIAOTAI_RTC_SESSION_IDLE);
    CHECK(fake_tirtc.stops == 1 && fake_tirtc.uninits == 1);
    /* No STARTED and no explicit stop. Release drives a rejected stop,
     * retries, then handles the synchronous confirmation and nested uninit. */
    fresh(NULL);
    CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_OK);
    reject_once = true;
    s_session.config.backend.ops->uninit(s_session.config.backend.self);
    CHECK(!reject_once && state() == XIAOTAI_RTC_SESSION_IDLE);
    CHECK(fake_tirtc.stops == 1 && fake_tirtc.uninits == 1);
    inline_stop = false;
}
#endif

static unsigned late_stops;
static void late_system(void *ctx, xiaotai_rtc_system_t event, int detail)
{
    (void)detail;
    if (event != XIAOTAI_RTC_SYSTEM_STOPPED) return;
    ++late_stops;
    if (ctx) {
        xiaotai_rtc_backend_t *b = ctx;
        b->ops->uninit(b->self);
        int next_detail;
        const xiaotai_rtc_upcalls_t next = {.on_system = late_system};
        CHECK(b->ops->start(b->self, &options, &next, &next_detail) == XIAOTAI_OK);
    }
}

/* No wake hook. STOPPED lands after the last timed poll but before release. */
static void late_stop_at_release(void)
{
    fake_tirtc_reset();
    xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(NULL);
    xiaotai_rtc_upcalls_t up = {.on_system = late_system};
    int detail;
    for (unsigned round = 0; round < 2; ++round) {
        CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_OK);
        if (!round) {
            fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
            CHECK(b.ops->poll(b.self) == 1);
        } else {
            /* Accepted start but no STARTED. A rejected stop can be retried. */
            fake_tirtc.stop_result = TIRTC_E_BUSY;
            CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_ERR_BUSY);
            CHECK(fake_tirtc.uninits == 1 && !b.ops->poll(b.self));
            fake_tirtc.stop_result = 0;
        }
        CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_OK);
        CHECK(!b.ops->poll(b.self));
        fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
        b.ops->uninit(b.self);
        CHECK(fake_tirtc.uninits == round + 1 && late_stops == round + 1);
        CHECK(!b.ops->poll(b.self));
        up.ctx = &b; /* next run releases synchronously inside STOPPED */
    }
    /* The outer release must not stop the run started by the nested upcall. */
    CHECK(fake_tirtc.inits == 3 && fake_tirtc.stops == 2);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(b.ops->poll(b.self) == 1 && late_stops == 3);
    b.ops->uninit(b.self);
    CHECK(fake_tirtc.uninits == 3);
}

static void video_burst(void)
{
    static const uint8_t idr[24U * 1024U] = {0, 0, 1, 7, 1, 0, 0, 1, 8, 1, 0, 0, 1, 5, 1};
    static const uint8_t delta[8U * 1024U] = {0, 0, 1, 0x41, 1};
    static const uint8_t pcma[160] = {0xd5};
    xiaotai_rtc_frame_t video = {.media = XIAOTAI_RTC_MEDIA_VIDEO, .stream = 11, .codec = XIAOTAI_RTC_VIDEO_H264};
    const xiaotai_rtc_frame_t audio = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 10};
    xiaotai_mem_stats_t saved;
    xiaotai_mem_stats(XIAOTAI_MEM_BULK, &saved);
    fake_has_external_ram = true;
    fresh(NULL);
    xiaotai_mem_host_set_free(16U << 20, 6U << 20);
    started();
    CHECK(!xiaotai_rtc_session_dial(&s_session, "peer", "token"));
    fake_tirtc.connect_cb(0, CONN(0x2003), fake_tirtc.connect_user);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_TALKING);
    CHECK(!xiaotai_rtc_session_send(&s_session, &audio, pcma, sizeof pcma));
    /* 640x480 at 20 fps. Stall for 1.5 s, then drain 12 KiB per frame. */
    queued_bytes = 0;
    for (unsigned i = 0; i < 120; ++i) {
        video.timestamp_ms = i * 50U;
        video.key = i % 40U == 0;
        const size_t n = video.key ? sizeof idr : sizeof delta;
        CHECK(xiaotai_rtc_session_send(&s_session, &video, video.key ? idr : delta, n) == XIAOTAI_OK);
        queued_bytes += n;
        if (i >= 30U) queued_bytes = queued_bytes > 12288U ? queued_bytes - 12288U : 0;
    }
    CHECK(queued_bytes == 0);
    const size_t limit = fake_tirtc.max_send_buffer;
    CHECK(limit >= 1024U * 1024U && limit <= 2U * 1024U * 1024U);
    /* An IDR still fits when P frames back off. Never borrow the audio reserve. */
    queued_bytes = limit * 6U / 8U;
    CHECK(xiaotai_rtc_session_send(&s_session, &video, delta, sizeof delta) == XIAOTAI_ERR_BUSY);
    video.key = true;
    CHECK(!xiaotai_rtc_session_send(&s_session, &video, idr, sizeof idr));
    queued_bytes = limit * 7U / 8U - sizeof idr + 1U;
    CHECK(xiaotai_rtc_session_send(&s_session, &video, idr, sizeof idr) == XIAOTAI_ERR_BUSY);
    CHECK(!xiaotai_rtc_session_send(&s_session, &audio, pcma, sizeof pcma));
    queued_bytes = 0;
    CHECK(!xiaotai_rtc_session_send(&s_session, &video, idr, sizeof idr));
    video.key = false;
    CHECK(!xiaotai_rtc_session_send(&s_session, &video, delta, sizeof delta));
    CHECK(!xiaotai_rtc_session_hangup(&s_session));
    fake_tirtc.cbs->on_disconnected(CONN(0x2003));
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_READY);
    stopped();
    xiaotai_mem_host_set_free(saved.total, saved.free);
    fake_has_external_ram = false;
}

static void external_send_buffer(void)
{
    static uint8_t big_idr[120U * 1024U];
    uint8_t pcma[160];
    memset(pcma, 0xd5, sizeof pcma);
    const xiaotai_rtc_frame_t audio = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 10, .timestamp_ms = 20};
    const xiaotai_rtc_frame_t video = {.media = XIAOTAI_RTC_MEDIA_VIDEO, .stream = 11, .key = true,
                                       .timestamp_ms = 40, .codec = XIAOTAI_RTC_VIDEO_H264};

    /* 1. Without external RAM: MAX_SEND_BUFFER is not overridden; 87.5 KiB budget rejects 120 KiB IDR. */
    fake_has_external_ram = false;
    queued_bytes = 0;
    fresh(NULL);
    started();
    CHECK(fake_tirtc.max_send_buffer_calls == 0U);
    CHECK(xiaotai_rtc_session_dial(&s_session, "peer", "token") == XIAOTAI_OK);
    fake_tirtc.connect_cb(0, CONN(0x2001), fake_tirtc.connect_user);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_TALKING);
    CHECK(xiaotai_rtc_session_send(&s_session, &audio, pcma, sizeof pcma) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_send(&s_session, &video, big_idr, sizeof big_idr) == XIAOTAI_ERR_BUSY);
    CHECK(xiaotai_rtc_session_hangup(&s_session) == XIAOTAI_OK);
    fake_tirtc.cbs->on_disconnected(CONN(0x2001));
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_READY);
    stopped();

    /* 2. With external RAM but no reported free headroom, BEFORE TiRtcInit():
     *    - Constrained/mini profile (XIAOTAI_TIRTC_HAS_JITTER == 0): 256 KiB (224 KiB video + 32 KiB audio).
     *    - Full external-RAM profile (otherwise): 2 MiB (1792 KiB video + 256 KiB audio). */
    fake_has_external_ram = true;
    queued_bytes = 0;
    fresh(NULL);
    started();
#if defined(XIAOTAI_TIRTC_HAS_JITTER) && (XIAOTAI_TIRTC_HAS_JITTER == 0)
    const uint32_t expected_limit = 256U * 1024U;
    const size_t ok_queued = 64U * 1024U;
    const size_t full_video_budget = 224U * 1024U;
#else
    const uint32_t expected_limit = 2U * 1024U * 1024U;
    const size_t ok_queued = 512U * 1024U;
    const size_t full_video_budget = 1792U * 1024U;
#endif
    CHECK(fake_tirtc.max_send_buffer_calls == 1U && fake_tirtc.max_send_buffer == expected_limit);
    CHECK(strstr(fake_tirtc.log, "log:cb log:level opt:links opt:sendbuf init") != NULL);
    CHECK(xiaotai_rtc_session_dial(&s_session, "peer", "token") == XIAOTAI_OK);
    fake_tirtc.connect_cb(0, CONN(0x2002), fake_tirtc.connect_user);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_TALKING);
    CHECK(xiaotai_rtc_session_send(&s_session, &audio, pcma, sizeof pcma) == XIAOTAI_OK);
    /* Large 120 KiB IDR passes within the 7/8 video budget. */
    queued_bytes = ok_queued;
    CHECK(xiaotai_rtc_session_send(&s_session, &video, big_idr, sizeof big_idr) == XIAOTAI_OK);
    /* Once queued reaches the 7/8 cap (leaving 1/8 for audio), video backs off while audio passes. */
    queued_bytes = full_video_budget;
    CHECK(xiaotai_rtc_session_send(&s_session, &video, big_idr, 1024U) == XIAOTAI_ERR_BUSY);
    CHECK(xiaotai_rtc_session_send(&s_session, &audio, pcma, sizeof pcma) == XIAOTAI_OK);
    queued_bytes = 0;
    CHECK(xiaotai_rtc_session_hangup(&s_session) == XIAOTAI_OK);
    fake_tirtc.cbs->on_disconnected(CONN(0x2002));
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_READY);
    stopped();

    /* 3. Option failure before TiRtcInit() aborts cleanly without calling TiRtcInit(). */
    fresh(NULL);
    fake_tirtc.send_buffer_option_result = TIRTC_E_INVALID_PARAMETER;
    CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(fake_tirtc.inits == 0U && fake_tirtc.uninits == 0U);
    fake_tirtc.send_buffer_option_result = 0;
    fake_has_external_ram = false;
}

typedef struct {
    xiaotai_rtc_conn_t conn;
    xiaotai_rtc_frame_t frame;
    size_t size;
    uint8_t bytes[XIAOTAI_RTC_TIRTC_FRAME_MAX];
} captured_audio_t;

static struct {
    captured_audio_t items[32];
    unsigned count;
    unsigned video_count;
    size_t last_video_size;
} s_audio_cap;

static void capture_audio_frame(void *ctx, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame,
                                const uint8_t *bytes, size_t size)
{
    (void)ctx;
    if (frame->media == XIAOTAI_RTC_MEDIA_VIDEO) {
        ++s_audio_cap.video_count;
        s_audio_cap.last_video_size = size;
        return;
    }
    if (frame->media != XIAOTAI_RTC_MEDIA_AUDIO) return;
    CHECK(s_audio_cap.count < sizeof s_audio_cap.items / sizeof s_audio_cap.items[0]);
    CHECK(size > 0U && size <= XIAOTAI_RTC_TIRTC_FRAME_MAX);
    captured_audio_t *slot = &s_audio_cap.items[s_audio_cap.count++];
    slot->conn = conn;
    slot->frame = *frame;
    slot->size = size;
    memcpy(slot->bytes, bytes, size);
}

static void fill_pattern(uint8_t *buf, size_t len, uint8_t seed)
{
    for (size_t i = 0; i < len; ++i) buf[i] = (uint8_t)((i * 37U + seed) & 0xFFU);
}

static void verify_audio_split(uint8_t stream_id, uint32_t base_ts, size_t total_len, uint8_t seed)
{
    static uint8_t payload[8192];
    CHECK(total_len <= sizeof payload);
    fill_pattern(payload, total_len, seed);
    memset(&s_audio_cap, 0, sizeof s_audio_cap);
    xiaotai_rtc_tirtc_stats_t st0, st1;
    xiaotai_rtc_tirtc_stats(&st0);

    const TIRTCFRAMEINFO fi = {.stream_id = stream_id,
                               .media = TIRTC_AUDIO_ALAW,
                               .flags = TIRTC_AUDIOSAMPLE_8K16B1C,
                               .ts = base_ts,
                               .length = (uint32_t)total_len};
    fake_tirtc.cbs->on_audio(CONN(0x3001), &fi, payload);

    const unsigned expected_chunks = (unsigned)((total_len + XIAOTAI_RTC_TIRTC_FRAME_MAX - 1U) /
                                                XIAOTAI_RTC_TIRTC_FRAME_MAX);
    CHECK(xiaotai_rtc_tirtc_poll() == expected_chunks);
    CHECK(s_audio_cap.count == expected_chunks);

    xiaotai_rtc_tirtc_stats(&st1);
    CHECK(st1.audio_received == st0.audio_received + 1U);
    CHECK(st1.audio_rejected == st0.audio_rejected);
    CHECK(st1.dropped == st0.dropped);

    size_t offset = 0U;
    for (unsigned i = 0; i < expected_chunks; ++i) {
        const size_t expect_len = (total_len - offset > XIAOTAI_RTC_TIRTC_FRAME_MAX)
                                      ? XIAOTAI_RTC_TIRTC_FRAME_MAX
                                      : (total_len - offset);
        const captured_audio_t *c = &s_audio_cap.items[i];
        CHECK(c->conn == 0x3001U);
        CHECK(c->frame.media == XIAOTAI_RTC_MEDIA_AUDIO);
        CHECK(c->frame.stream == stream_id);
        CHECK(c->frame.codec == XIAOTAI_RTC_VIDEO_NONE);
        CHECK(!c->frame.key);
        CHECK(c->size == expect_len);
        CHECK(c->frame.timestamp_ms == (uint32_t)(base_ts + (uint32_t)(offset / 8U)));
        CHECK(memcmp(c->bytes, payload + offset, expect_len) == 0);
        offset += expect_len;
    }
    CHECK(offset == total_len);
}

static void audio_chunking_and_limits(void)
{
    fake_tirtc_reset();
    const xiaotai_rtc_tirtc_config_t cfg = {.accept_inbound = true};
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&cfg);
    const xiaotai_rtc_upcalls_t up = {.on_frame = capture_audio_frame};
    int detail = 0;
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);

    /* 1. Single chunk (<= 320B) and multi-chunk 8kHz A-law packets (640B, 1024B, 1500B, 5120B). */
    verify_audio_split(14U, 1000U, 160U, 0x11U);
    verify_audio_split(0U, 2000U, 640U, 0x22U);
    verify_audio_split(10U, 3000U, 1024U, 0x33U);
    verify_audio_split(14U, 4000U, 1500U, 0x44U);
    verify_audio_split(7U, 5000U, XIAOTAI_RTC_TIRTC_QUEUE * XIAOTAI_RTC_TIRTC_FRAME_MAX, 0x55U);

    /* 2. 32-bit timestamp wrap-around boundary (0xFFFFFFE0 + 40 = 0x00000008). */
    verify_audio_split(0U, 0xFFFFFFE0U, 1024U, 0x66U);

    /* 3. 8192B max accepted packet boundary: not rejected; fills ring (16 chunks = 5120B) in exact
     *    order and aborts remaining chunks on first full-ring failure without out-of-order frames. */
    static uint8_t max_pkt[8193];
    fill_pattern(max_pkt, sizeof max_pkt, 0x77U);
    memset(&s_audio_cap, 0, sizeof s_audio_cap);
    xiaotai_rtc_tirtc_stats_t st0, st1;
    xiaotai_rtc_tirtc_stats(&st0);
    TIRTCFRAMEINFO fi = {.stream_id = 0U,
                         .media = TIRTC_AUDIO_ALAW,
                         .flags = TIRTC_AUDIOSAMPLE_8K16B1C,
                         .ts = 6000U,
                         .length = 8192U};
    fake_tirtc.cbs->on_audio(CONN(0x3001), &fi, max_pkt);
    xiaotai_rtc_tirtc_stats(&st1);
    CHECK(st1.audio_received == st0.audio_received + 1U);
    CHECK(st1.audio_rejected == st0.audio_rejected);
    CHECK(st1.dropped == st0.dropped + 1U);
    CHECK(xiaotai_rtc_tirtc_poll() == XIAOTAI_RTC_TIRTC_QUEUE);
    CHECK(s_audio_cap.count == XIAOTAI_RTC_TIRTC_QUEUE);
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_QUEUE; ++i) {
        const size_t off = (size_t)i * XIAOTAI_RTC_TIRTC_FRAME_MAX;
        CHECK(s_audio_cap.items[i].size == XIAOTAI_RTC_TIRTC_FRAME_MAX);
        CHECK(s_audio_cap.items[i].frame.timestamp_ms == (uint32_t)(6000U + (uint32_t)(off / 8U)));
        CHECK(memcmp(s_audio_cap.items[i].bytes, max_pkt + off, XIAOTAI_RTC_TIRTC_FRAME_MAX) == 0);
    }

    /* 4. Mid-packet queue-full abort: pre-fill 14 slots (2 free), send 1024B (4 chunks).
     *    Chunks 0 & 1 enqueue; chunk 2 fails -> abort immediately (chunk 3 never attempted, dropped +1). */
    memset(&s_audio_cap, 0, sizeof s_audio_cap);
    xiaotai_rtc_tirtc_stats(&st0);
    const TIRTCFRAMEINFO msg_fi = {.media = TIRTC_MEDIA_MESSAGE, .length = 1U};
    uint8_t msg_byte = 0xAAU;
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_QUEUE - 2U; ++i)
        fake_tirtc.cbs->on_message(CONN(0x3001), &msg_fi, &msg_byte);
    fi = (TIRTCFRAMEINFO){.stream_id = 14U,
                          .media = TIRTC_AUDIO_ALAW,
                          .flags = TIRTC_AUDIOSAMPLE_8K16B1C,
                          .ts = 7000U,
                          .length = 1024U};
    fake_tirtc.cbs->on_audio(CONN(0x3001), &fi, max_pkt);
    xiaotai_rtc_tirtc_stats(&st1);
    CHECK(st1.audio_received == st0.audio_received + 1U);
    CHECK(st1.audio_rejected == st0.audio_rejected);
    CHECK(st1.dropped == st0.dropped + 1U);
    CHECK(xiaotai_rtc_tirtc_poll() == XIAOTAI_RTC_TIRTC_QUEUE);
    CHECK(s_audio_cap.count == 2U);
    CHECK(s_audio_cap.items[0].size == 320U && s_audio_cap.items[0].frame.timestamp_ms == 7000U &&
          memcmp(s_audio_cap.items[0].bytes, max_pkt, 320U) == 0);
    CHECK(s_audio_cap.items[1].size == 320U && s_audio_cap.items[1].frame.timestamp_ms == 7040U &&
          memcmp(s_audio_cap.items[1].bytes, max_pkt + 320U, 320U) == 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 0U);

    /* 5. Rejected packets: 0 length, 8193B (> 8192U), NULL fi/data, non-ALAW, non-8K16B1C. */
    xiaotai_rtc_tirtc_stats(&st0);
    fake_tirtc.cbs->on_audio(CONN(0x3001), NULL, max_pkt);
    fi = (TIRTCFRAMEINFO){.stream_id = 14U, .media = TIRTC_AUDIO_ALAW, .flags = TIRTC_AUDIOSAMPLE_8K16B1C,
                          .ts = 8000U, .length = 160U};
    fake_tirtc.cbs->on_audio(CONN(0x3001), &fi, NULL);
    fi.length = 0U;
    fake_tirtc.cbs->on_audio(CONN(0x3001), &fi, max_pkt);
    fi.length = 8193U;
    fake_tirtc.cbs->on_audio(CONN(0x3001), &fi, max_pkt);
    fi.length = 160U;
    fi.media = TIRTC_AUDIO_PCM;
    fake_tirtc.cbs->on_audio(CONN(0x3001), &fi, max_pkt);
    fi.media = TIRTC_AUDIO_ALAW;
    fi.flags = TIRTC_AUDIOSAMPLE_16K16B1C;
    fake_tirtc.cbs->on_audio(CONN(0x3001), &fi, max_pkt);
    xiaotai_rtc_tirtc_stats(&st1);
    CHECK(st1.audio_rejected == st0.audio_rejected + 6U);
    CHECK(st1.audio_received == st0.audio_received);
    CHECK(st1.dropped == st0.dropped);
    CHECK(xiaotai_rtc_tirtc_poll() == 0U);

    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    (void)xiaotai_rtc_tirtc_poll();
    b.ops->uninit(b.self);

    /* 6. Pooled video mode with small pool->frame_bytes (160B and 240B):
     *    audio stays on the inline 320B ring unaffected by video_pool, while video respects pool->frame_bytes. */
    const uint32_t small_pools[] = {160U, 240U};
    for (size_t p = 0; p < sizeof small_pools / sizeof small_pools[0]; ++p) {
        uint8_t pool_buf[240];
        fake_tirtc_reset();
        const xiaotai_rtc_tirtc_config_t pcfg = {.accept_inbound = true,
                                                 .video_pool = {pool_buf, 1U, small_pools[p]}};
        const xiaotai_rtc_backend_t pb = xiaotai_rtc_tirtc(&pcfg);
        CHECK(pb.ops->start(pb.self, &options, &up, &detail) == XIAOTAI_OK);
        fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
        CHECK(xiaotai_rtc_tirtc_poll() == 1U);

        verify_audio_split(0U, 9000U + (uint32_t)p * 1000U, 640U, (uint8_t)(0x80U + p));
        verify_audio_split(14U, 11000U + (uint32_t)p * 1000U, 1024U, (uint8_t)(0x90U + p));

        memset(&s_audio_cap, 0, sizeof s_audio_cap);
        xiaotai_rtc_tirtc_stats(&st0);
        TIRTCFRAMEINFO vfi = {.stream_id = 11U, .media = TIRTC_VIDEO_H264, .flags = TIRTC_FRAME_FLAG_KEY_FRAME,
                              .ts = 100U, .length = small_pools[p]};
        fake_tirtc.cbs->on_video(CONN(0x3001), &vfi, max_pkt);
        vfi.length = small_pools[p] + 1U;
        fake_tirtc.cbs->on_video(CONN(0x3001), &vfi, max_pkt);
        CHECK(xiaotai_rtc_tirtc_poll() == 1U);
        CHECK(s_audio_cap.video_count == 1U && s_audio_cap.last_video_size == small_pools[p]);
        xiaotai_rtc_tirtc_stats(&st1);
        CHECK(st1.dropped == st0.dropped + 1U);

        CHECK(pb.ops->stop(pb.self, &detail) == XIAOTAI_OK);
        fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
        (void)xiaotai_rtc_tirtc_poll();
        pb.ops->uninit(pb.self);
    }
    (void)xiaotai_rtc_tirtc(NULL);
}

static struct {
    unsigned count;
    xiaotai_rtc_media_t media[8];
    uint8_t stream[8];
    bool on[8];
} s_sub_cap;

static void capture_subscription(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_media_t media,
                                 uint8_t stream, bool remote, bool on)
{
    (void)ctx;
    CHECK(conn == 0x3002U && remote);
    CHECK(s_sub_cap.count < 8U);
    s_sub_cap.media[s_sub_cap.count] = media;
    s_sub_cap.stream[s_sub_cap.count] = stream;
    s_sub_cap.on[s_sub_cap.count] = on;
    ++s_sub_cap.count;
}

/* Saturating s.cells[] with a split downlink audio burst must never drop
 * remote audio/video subscribe or unsubscribe events. */
static void subscription_isolated_from_media_burst(void)
{
    fake_tirtc_reset();
    memset(&s_audio_cap, 0, sizeof s_audio_cap);
    memset(&s_sub_cap, 0, sizeof s_sub_cap);
    const xiaotai_rtc_tirtc_config_t cfg = {.accept_inbound = true};
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&cfg);
    const xiaotai_rtc_upcalls_t up = {.on_frame = capture_audio_frame, .on_subscription = capture_subscription};
    int detail = 0;
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);

    static uint8_t burst[8192];
    fill_pattern(burst, sizeof burst, 0x3AU);
    const TIRTCFRAMEINFO fi = {.stream_id = 14U,
                               .media = TIRTC_AUDIO_ALAW,
                               .flags = TIRTC_AUDIOSAMPLE_8K16B1C,
                               .ts = 1000U,
                               .length = sizeof burst};
    fake_tirtc.cbs->on_audio(CONN(0x3002), &fi, burst);

    /* s.cells[] is now completely full; subscriptions must still succeed without BUSY. */
    CHECK(fake_tirtc.cbs->on_subscribe_audio(CONN(0x3002), 10U) == 0);
    fake_tirtc.cbs->on_unsubscribe_audio(CONN(0x3002), 10U);
    CHECK(fake_tirtc.cbs->on_subscribe_audio(CONN(0x3002), 10U) == 0);
    CHECK(fake_tirtc.cbs->on_subscribe_video(CONN(0x3002), 11U) == 0);

    CHECK(xiaotai_rtc_tirtc_poll() == XIAOTAI_RTC_TIRTC_QUEUE + 4U);
    CHECK(s_audio_cap.count == XIAOTAI_RTC_TIRTC_QUEUE);
    CHECK(s_sub_cap.count == 4U);
    CHECK(s_sub_cap.media[0] == XIAOTAI_RTC_MEDIA_AUDIO && s_sub_cap.stream[0] == 10U && s_sub_cap.on[0]);
    CHECK(s_sub_cap.media[1] == XIAOTAI_RTC_MEDIA_AUDIO && s_sub_cap.stream[1] == 10U && !s_sub_cap.on[1]);
    CHECK(s_sub_cap.media[2] == XIAOTAI_RTC_MEDIA_AUDIO && s_sub_cap.stream[2] == 10U && s_sub_cap.on[2]);
    CHECK(s_sub_cap.media[3] == XIAOTAI_RTC_MEDIA_VIDEO && s_sub_cap.stream[3] == 11U && s_sub_cap.on[3]);

    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);
    b.ops->uninit(b.self);
    (void)xiaotai_rtc_tirtc(NULL);
}

static struct {
    unsigned seq;
    unsigned inbound_seq;
    unsigned connected_seq;
    unsigned sub_count;
    unsigned sub_seq[8];
    xiaotai_rtc_conn_t sub_conn[8];
    xiaotai_rtc_media_t sub_media[8];
    uint8_t sub_stream[8];
    bool sub_on[8];
    unsigned closed_count;
} s_sub_ord;

static void ord_inbound(void *ctx, xiaotai_rtc_conn_t conn)
{
    (void)ctx;
    (void)conn;
    s_sub_ord.inbound_seq = ++s_sub_ord.seq;
}

static void ord_connected(void *ctx, uint32_t request, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    (void)ctx;
    (void)request;
    (void)conn;
    (void)reason;
    (void)detail;
    s_sub_ord.connected_seq = ++s_sub_ord.seq;
}

static void ord_subscription(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_media_t media, uint8_t stream,
                             bool remote, bool on)
{
    (void)ctx;
    CHECK(remote);
    CHECK(s_sub_ord.sub_count < 8U);
    const unsigned idx = s_sub_ord.sub_count++;
    s_sub_ord.sub_seq[idx] = ++s_sub_ord.seq;
    s_sub_ord.sub_conn[idx] = conn;
    s_sub_ord.sub_media[idx] = media;
    s_sub_ord.sub_stream[idx] = stream;
    s_sub_ord.sub_on[idx] = on;
}

static void ord_closed(void *ctx, xiaotai_rtc_conn_t conn)
{
    (void)ctx;
    (void)conn;
    ++s_sub_ord.closed_count;
}

/* Same-batch connection open + early subscriptions must deliver EV_INBOUND /
 * EV_CONNECTED before on_subscription(), and refused inbound connections must
 * filter same-batch subscriptions even if EV_CLOSED lands in the same batch. */
static void subscription_order_and_refused_filter(void)
{
    int detail = 0;

    /* 1. Inbound accepted + remote video/audio subscribe in one poll batch. */
    fake_tirtc_reset();
    memset(&s_sub_ord, 0, sizeof s_sub_ord);
    const xiaotai_rtc_tirtc_config_t accept_cfg = {.accept_inbound = true};
    const xiaotai_rtc_backend_t b1 = xiaotai_rtc_tirtc(&accept_cfg);
    const xiaotai_rtc_upcalls_t up = {.on_inbound = ord_inbound,
                                      .on_connected = ord_connected,
                                      .on_subscription = ord_subscription,
                                      .on_closed = ord_closed};
    CHECK(b1.ops->start(b1.self, &options, &up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);

    fake_tirtc.cbs->on_conn_accepted(CONN(0x5101));
    CHECK(fake_tirtc.cbs->on_subscribe_video(CONN(0x5101), 11U) == 0);
    CHECK(fake_tirtc.cbs->on_subscribe_audio(CONN(0x5101), 10U) == 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 3U);
    CHECK(s_sub_ord.inbound_seq == 1U && s_sub_ord.sub_count == 2U);
    CHECK(s_sub_ord.sub_seq[0] == 2U && s_sub_ord.sub_conn[0] == 0x5101U &&
          s_sub_ord.sub_media[0] == XIAOTAI_RTC_MEDIA_VIDEO && s_sub_ord.sub_stream[0] == 11U && s_sub_ord.sub_on[0]);
    CHECK(s_sub_ord.sub_seq[1] == 3U && s_sub_ord.sub_conn[1] == 0x5101U &&
          s_sub_ord.sub_media[1] == XIAOTAI_RTC_MEDIA_AUDIO && s_sub_ord.sub_stream[1] == 10U && s_sub_ord.sub_on[1]);

    CHECK(b1.ops->stop(b1.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);
    b1.ops->uninit(b1.self);

    /* 2. Outbound connect_result + early subscribe in one batch, plus refused
     *    inbound + subscribe + disconnect in one batch (accept_inbound == false). */
    fake_tirtc_reset();
    memset(&s_sub_ord, 0, sizeof s_sub_ord);
    const xiaotai_rtc_backend_t b2 = xiaotai_rtc_tirtc(NULL);
    CHECK(b2.ops->start(b2.self, &options, &up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);

    CHECK(b2.ops->connect(b2.self, "peer", "tok", 9U, &detail) == XIAOTAI_OK);
    fake_tirtc.connect_cb(0, CONN(0x5102), fake_tirtc.connect_user);
    CHECK(fake_tirtc.cbs->on_subscribe_audio(CONN(0x5102), 10U) == 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 2U);
    CHECK(s_sub_ord.connected_seq == 1U && s_sub_ord.sub_count == 1U && s_sub_ord.sub_seq[0] == 2U &&
          s_sub_ord.sub_conn[0] == 0x5102U && s_sub_ord.sub_media[0] == XIAOTAI_RTC_MEDIA_AUDIO);

    /* Refused inbound connection: its same-batch subscriptions and close must be filtered. */
    s_sub_ord.sub_count = 0;
    s_sub_ord.closed_count = 0;
    fake_tirtc.cbs->on_conn_accepted(CONN(0x5103));
    CHECK(fake_tirtc.cbs->on_subscribe_audio(CONN(0x5103), 10U) == 0);
    CHECK(fake_tirtc.cbs->on_subscribe_video(CONN(0x5103), 11U) == 0);
    fake_tirtc.cbs->on_disconnected(CONN(0x5103));
    CHECK(xiaotai_rtc_tirtc_poll() == 4U);
    CHECK(fake_tirtc.disconnects == 1U && fake_tirtc.last_disconnect == CONN(0x5103));
    CHECK(s_sub_ord.sub_count == 0U && s_sub_ord.closed_count == 0U);

    CHECK(b2.ops->stop(b2.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);
    b2.ops->uninit(b2.self);
    (void)xiaotai_rtc_tirtc(NULL);
}

static void log_callback_and_text_options(void)
{
    const uint8_t saved_level = xiaotai_log_level();
    CHECK(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_INFO) == XIAOTAI_OK);

    fake_tirtc_reset();
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(NULL);
    const xiaotai_rtc_upcalls_t up = {0};
    int detail = 0;
    xiaotai_rtc_start_t start_opts = {
        .device_id = "dev-01",
        .device_secret = "sec-exact",
        .endpoint = "http://rtc.example.invalid",
        .client_id = "cid-42",
        .links = 1,
    };
    CHECK(b.ops->start(b.self, &start_opts, &up, &detail) == XIAOTAI_OK);
    /* Callback and level MUST be installed before TiRtcInit(). */
    const char *pos_cb = strstr(fake_tirtc.log, "log:cb");
    const char *pos_lvl = strstr(fake_tirtc.log, "log:level");
    const char *pos_init = strstr(fake_tirtc.log, "init");
    CHECK(pos_cb && pos_lvl && pos_init && pos_cb < pos_init && pos_lvl < pos_init);
    CHECK(fake_tirtc.log_cb != NULL && fake_tirtc.log_level == 2);

    /* String options must pass exact byte length without trailing NUL. */
    CHECK(fake_tirtc.endpoint_length == strlen(start_opts.endpoint) &&
          strcmp(fake_tirtc.endpoint_value, start_opts.endpoint) == 0);
    CHECK(fake_tirtc.secret_length == strlen(start_opts.device_secret) &&
          strcmp(fake_tirtc.secret_value, start_opts.device_secret) == 0);
    CHECK(fake_tirtc.client_id_length == strlen(start_opts.client_id) &&
          strcmp(fake_tirtc.client_id_value, start_opts.client_id) == 0);

    /* Exercise log callback with edge inputs (NULL, empty, CRLF-only, non-NUL-terminated
     * format specifiers, and multi-slice >300B lines) under both WARN and DEBUG gates. */
    fake_tirtc.log_cb(NULL, 10U);
    fake_tirtc.log_cb("ignored", 0U);
    fake_tirtc.log_cb("\r\n\n", 3U);
    const char non_nul[8] = {'%', 's', '%', 'n', '%', 'x', '!', 'Z'};
    fake_tirtc.log_cb(non_nul, sizeof non_nul);
    char long_line[320];
    memset(long_line, 'A', sizeof long_line);
    long_line[318] = '\r';
    long_line[319] = '\n';
    fake_tirtc.log_cb(long_line, sizeof long_line);

    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    (void)xiaotai_rtc_tirtc_poll();
    b.ops->uninit(b.self);

    /* DEBUG log level maps to TiRTC INFO (4), never >10 transport diagnostics. */
    CHECK(xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_DEBUG) == XIAOTAI_OK);
    fake_tirtc_reset();
    CHECK(b.ops->start(b.self, &start_opts, &up, &detail) == XIAOTAI_OK);
    CHECK(fake_tirtc.log_cb != NULL && fake_tirtc.log_level == 4);
    fake_tirtc.log_cb(non_nul, sizeof non_nul);
    fake_tirtc.log_cb(long_line, sizeof long_line);
    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    (void)xiaotai_rtc_tirtc_poll();
    b.ops->uninit(b.self);

    CHECK(xiaotai_log_set_level(saved_level) == XIAOTAI_OK);
}

typedef struct {
    unsigned id;
    unsigned iterations;
} stress_worker_t;

static void *stress_callback_worker(void *arg)
{
    const stress_worker_t *w = arg;
    uint8_t audio_pkt[640];
    memset(audio_pkt, (int)(0x40U + w->id), sizeof audio_pkt);
    for (unsigned i = 0; i < w->iterations; ++i) {
        if ((i & 3U) == 0U) {
            /* Invalid audio sample flags -> exercises locked audio_rejected counter. */
            const TIRTCFRAMEINFO bad = {.stream_id = (uint8_t)w->id,
                                        .media = TIRTC_AUDIO_ALAW,
                                        .flags = TIRTC_AUDIOSAMPLE_16K16B1C,
                                        .ts = i * 20U,
                                        .length = 160U};
            fake_tirtc.cbs->on_audio(CONN(0x4001), &bad, audio_pkt);
        } else {
            const TIRTCFRAMEINFO ok = {.stream_id = (uint8_t)w->id,
                                       .media = TIRTC_AUDIO_ALAW,
                                       .flags = TIRTC_AUDIOSAMPLE_8K16B1C,
                                       .ts = i * 80U,
                                       .length = sizeof audio_pkt};
            fake_tirtc.cbs->on_audio(CONN(0x4001), &ok, audio_pkt);
        }
        if ((i & 7U) == 0U) {
            static const char cmd[] = "{\"ok\":true}";
            fake_tirtc.cbs->on_command(CONN(0x4001), 0x2200U + w->id, cmd, (uint32_t)sizeof cmd - 1U);
        }
    }
    return NULL;
}

static void noop_frame(void *ctx, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame,
                       const uint8_t *bytes, size_t size)
{
    (void)ctx;
    (void)conn;
    (void)frame;
    (void)bytes;
    (void)size;
}

static void noop_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
    (void)ctx;
    (void)conn;
    (void)word;
    (void)data;
    (void)size;
}

static void concurrent_callbacks_and_stats(void)
{
    fake_tirtc_reset();
    const xiaotai_rtc_tirtc_config_t cfg = {.accept_inbound = true};
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&cfg);
    const xiaotai_rtc_upcalls_t up = {.on_frame = noop_frame, .on_command = noop_command};
    int detail = 0;
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);

    xiaotai_rtc_tirtc_stats_t st0, st1;
    xiaotai_rtc_tirtc_stats(&st0);

    enum { WORKERS = 3, ITERS = 80 };
    pthread_t threads[WORKERS];
    stress_worker_t args[WORKERS];
    for (unsigned i = 0; i < WORKERS; ++i) {
        args[i] = (stress_worker_t){.id = i + 1U, .iterations = ITERS};
        CHECK(pthread_create(&threads[i], NULL, stress_callback_worker, &args[i]) == 0);
    }
    for (unsigned poll_round = 0; poll_round < 200U; ++poll_round) {
        (void)xiaotai_rtc_tirtc_poll();
        xiaotai_rtc_tirtc_stats(&st1);
    }
    for (unsigned i = 0; i < WORKERS; ++i) CHECK(pthread_join(threads[i], NULL) == 0);
    while (xiaotai_rtc_tirtc_poll() > 0U) {
    }

    xiaotai_rtc_tirtc_stats(&st1);
    const unsigned expected_rejected = WORKERS * (ITERS / 4U);
    const unsigned expected_received = WORKERS * (ITERS - ITERS / 4U);
    const unsigned expected_cmds = WORKERS * (ITERS / 8U);
    CHECK(st1.audio_rejected - st0.audio_rejected == expected_rejected);
    CHECK(st1.audio_received - st0.audio_received == expected_received);
    CHECK((st1.commands_received - st0.commands_received) + (st1.commands_dropped - st0.commands_dropped) ==
          expected_cmds);

    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);
    b.ops->uninit(b.self);
    (void)xiaotai_rtc_tirtc(NULL);
}

#if XIAOTAI_RTC_EXTENDED_SDK
/* Bulk media is opt-in. Exercise actual callbacks and a JPEG over UINT16_MAX. */
enum { BULK_SLOTS = 3 };
static int received, closed, remote_changes, local_changes;
static void bulk_frame(void *ctx, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame,
                       const uint8_t *data, size_t size)
{
    (void)ctx;
    CHECK(conn == 77);
    if (frame->media == XIAOTAI_RTC_MEDIA_VIDEO) {
        CHECK(frame->codec == XIAOTAI_RTC_VIDEO_MJPEG && size == 70001);
        CHECK(frame->key == (received < BULK_SLOTS));
        CHECK(data[0] == 0xff && data[size - 1] == 0xd9);
    } else {
        CHECK(frame->media == XIAOTAI_RTC_MEDIA_AUDIO && frame->codec == XIAOTAI_RTC_AUDIO_OPUS_16K);
        CHECK(!frame->key); /* Audio flags encode the sample format, not a key frame. */
        CHECK(size == 521 && data[520] == 0x73);
    }
    ++received;
}
static unsigned boundaries;
static void bulk_command(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
    (void)ctx;
    CHECK(conn == 77 && word == 0x2100 && size == 1);
    CHECK(received == data[0]);
    ++boundaries;
}
static void bulk_closed(void *ctx, xiaotai_rtc_conn_t conn)
{
    (void)ctx;
    CHECK(conn == 77);
    ++closed;
}
static void bulk_subscription(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_media_t media, uint8_t id,
                              bool remote, bool on)
{
    (void)ctx;
    CHECK(conn == 77 && media == XIAOTAI_RTC_MEDIA_VIDEO && id == 11);
    if (remote) {
        CHECK(on);
        ++remote_changes;
    } else {
        CHECK(on == (local_changes == 0));
        ++local_changes;
    }
}
static void full_duplex_media(void)
{
    fake_tirtc_reset();
    static uint8_t jpeg[70001];
    jpeg[0] = 0xff;
    jpeg[70000] = 0xd9;
    uint8_t opus[521] = {0};
    opus[520] = 0x73;
    static uint8_t pool[BULK_SLOTS * sizeof jpeg];
    const xiaotai_rtc_tirtc_config_t cfg = {.opus_16k = true, .video_pool = {pool, BULK_SLOTS, sizeof jpeg}};
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(&cfg);
    CHECK(b.ops->caps(b.self)->opus_16k_duplex && !b.ops->caps(b.self)->alaw_16k_up_opus_16k_down);
    const xiaotai_rtc_upcalls_t up = {.on_frame = bulk_frame, .on_closed = bulk_closed,
                                        .on_subscription = bulk_subscription, .on_command = bulk_command};
    int detail = 0;
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_OK);
    const xiaotai_rtc_frame_t audio = {.stream = 1, .media = XIAOTAI_RTC_MEDIA_AUDIO, .codec = XIAOTAI_RTC_AUDIO_OPUS_16K};
    CHECK(b.ops->send(b.self, 77, &audio, NULL, 0, &detail) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_rtc_frame_t invalid = audio;
    invalid.key = true;
    CHECK(b.ops->send(b.self, 77, &invalid, opus, sizeof opus, &detail) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(b.ops->send(b.self, 77, &audio, opus, sizeof opus, &detail) == XIAOTAI_OK);
    CHECK(fake_tirtc.sent.media == TIRTC_AUDIO_OPUS && fake_tirtc.sent.flags == TIRTC_AUDIOSAMPLE_16K16B1C);
    CHECK(fake_tirtc.max_send_buffer_calls == 1U && fake_tirtc.max_send_buffer == 1024U * 1024U);
    CHECK(strstr(fake_tirtc.log, "opt:links opt:sendbuf init") != NULL);
    const xiaotai_rtc_frame_t video = {.media = XIAOTAI_RTC_MEDIA_VIDEO, .stream = 11, .key = true,
                                       .timestamp_ms = 40, .codec = XIAOTAI_RTC_VIDEO_MJPEG};
    queued_bytes = 896U * 1024U - sizeof jpeg;
    CHECK(b.ops->send(b.self, 77, &video, jpeg, sizeof jpeg, &detail) == XIAOTAI_OK);
    ++queued_bytes;
    CHECK(b.ops->send(b.self, 77, &video, jpeg, sizeof jpeg, &detail) == XIAOTAI_ERR_BUSY);
    queued_bytes = 0;
    CHECK(!b.ops->reject_service);
    CHECK(b.ops->subscribe_video(b.self, 77, 11, true, &detail) == XIAOTAI_OK);
    CHECK(b.ops->subscribe_video(b.self, 77, 11, false, &detail) == XIAOTAI_OK);
    CHECK(fake_tirtc.cbs->on_subscribe_video(CONN(77), 11) == 0);
    TIRTCFRAMEINFO fi = {.stream_id = 11, .media = TIRTC_VIDEO_JPEG, .length = sizeof jpeg,
                         .flags = TIRTC_FRAME_FLAG_KEY_FRAME};
    xiaotai_rtc_tirtc_stats_t before, after;
    xiaotai_rtc_tirtc_stats(&before);
    for (int i = 0; i < 12; ++i) fake_tirtc.cbs->on_video(CONN(77), &fi, jpeg);
    ++fi.length;
    fake_tirtc.cbs->on_video(CONN(77), &fi, jpeg);
    jpeg[0] = 0; /* the borrow ended at the callback boundary */
    fi = (TIRTCFRAMEINFO){.stream_id = 1, .media = TIRTC_AUDIO_OPUS, .length = sizeof opus,
                          .flags = TIRTC_AUDIOSAMPLE_16K16B1C};
    TIRTCFRAMEINFO oversized = fi;
    uint8_t large[XIAOTAI_RTC_TIRTC_OPUS_MAX + 1U] = {0};
    oversized.length = sizeof large;
    fake_tirtc.cbs->on_audio(CONN(77), &oversized, large);
    xiaotai_rtc_tirtc_stats(&after);
    CHECK(after.audio_rejected == before.audio_rejected + 1U);
    /* A boundary belongs between the frames that preceded and followed
     * its callback, even if the owner polls only after a whole burst. */
    uint8_t expected = BULK_SLOTS;
    fake_tirtc.cbs->on_command(CONN(77), 0x2100, &expected, 1);
    enum { BURST = 10 };
    for (int i = 0; i < BURST; ++i) {
        fake_tirtc.cbs->on_audio(CONN(77), &fi, opus);
        if (i == 3) {
            expected += 4;
            fake_tirtc.cbs->on_command(CONN(77), 0x2100, &expected, 1);
        }
    }
    opus[520] = 0;
    fake_tirtc.cbs->on_disconnected(CONN(77));
    CHECK(!received && !closed && !remote_changes && local_changes == 2);
    (void)xiaotai_rtc_tirtc_poll();
    xiaotai_rtc_tirtc_stats(&after);
    CHECK(boundaries == 2 && received == BULK_SLOTS + BURST && closed == 1 && remote_changes == 1 && local_changes == 2);
    CHECK(after.dropped - before.dropped == 13 - BULK_SLOTS);

    /* Refill the frame pool, then fill the control ring. A stopped latch
     * must survive saturation, close admission and retire all borrowed frames. */
    jpeg[0] = 0xff;
    fi = (TIRTCFRAMEINFO){.stream_id = 11, .media = TIRTC_VIDEO_JPEG, .length = sizeof jpeg};
    for (unsigned i = 0; i < BULK_SLOTS; ++i) fake_tirtc.cbs->on_video(CONN(77), &fi, jpeg);
    for (unsigned i = BULK_SLOTS; i < XIAOTAI_RTC_TIRTC_QUEUE; ++i)
        fake_tirtc.cbs->on_request_key_frame(CONN(77), 11);
    fake_tirtc.stop_result = TIRTC_E_BUSY;
    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_ERR_BUSY);
    fake_tirtc.stop_result = 0;
    CHECK(b.ops->stop(b.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(b.ops->poll(b.self) == XIAOTAI_RTC_TIRTC_QUEUE + 1U);
    CHECK(received == 2 * BULK_SLOTS + BURST);
    CHECK(fake_tirtc.cbs->on_subscribe_video(CONN(77), 11) == TIRTC_E_BUSY);
    fake_tirtc.cbs->on_video(CONN(77), &fi, jpeg);
    CHECK(!b.ops->poll(b.self));
    b.ops->uninit(b.self);
    CHECK(fake_tirtc.uninits == 1);
    /* The next session must not replay a late callback. */
    fresh(NULL);
    started();
    stopped();
}

static struct {
    unsigned keys;
    unsigned cmds;
    unsigned subs;
    bool inject_on_key;
    bool inject_on_sub;
} s_budget;

static void budget_key(void *ctx, xiaotai_rtc_conn_t conn, uint8_t stream)
{
    (void)ctx;
    (void)stream;
    ++s_budget.keys;
    if (s_budget.inject_on_key) {
        s_budget.inject_on_key = false;
        fake_tirtc.cbs->on_request_key_frame(CONN((uintptr_t)conn), 99U);
    }
}

static void budget_cmd(void *ctx, xiaotai_rtc_conn_t conn, uint32_t word, const uint8_t *data, size_t size)
{
    (void)ctx;
    (void)conn;
    (void)word;
    (void)data;
    (void)size;
    ++s_budget.cmds;
}

static void budget_sub(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_media_t media, uint8_t stream, bool remote,
                       bool on)
{
    (void)ctx;
    (void)media;
    (void)stream;
    (void)remote;
    (void)on;
    ++s_budget.subs;
    if (s_budget.inject_on_sub) {
        s_budget.inject_on_sub = false;
        fake_tirtc.cbs->on_request_key_frame(CONN((uintptr_t)conn), 98U);
    }
}

/* opus_16k mode: verify same-batch connection/subscription ordering, refused
 * filtering, and wake_owner() re-arming keyed strictly on poll_ordered()
 * budget exhaustion (not total n including subscriptions). */
static void opus_16k_subscription_order_and_wake_budget(void)
{
    int detail = 0;

    /* 1. Same-batch inbound + subscribe ordering in opus_16k mode. */
    fake_tirtc_reset();
    memset(&s_sub_ord, 0, sizeof s_sub_ord);
    const xiaotai_rtc_tirtc_config_t accept_cfg = {.accept_inbound = true, .opus_16k = true};
    const xiaotai_rtc_backend_t b1 = xiaotai_rtc_tirtc(&accept_cfg);
    const xiaotai_rtc_upcalls_t ord_up = {.on_inbound = ord_inbound,
                                          .on_subscription = ord_subscription,
                                          .on_closed = ord_closed};
    CHECK(b1.ops->start(b1.self, &options, &ord_up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);
    fake_tirtc.cbs->on_conn_accepted(CONN(0x6101));
    CHECK(fake_tirtc.cbs->on_subscribe_video(CONN(0x6101), 11U) == 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 2U);
    CHECK(s_sub_ord.inbound_seq == 1U && s_sub_ord.sub_count == 1U && s_sub_ord.sub_seq[0] == 2U);
    CHECK(b1.ops->stop(b1.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);
    b1.ops->uninit(b1.self);

    /* 2. Refused inbound + same-batch subscribe + disconnect filtered in opus_16k mode. */
    fake_tirtc_reset();
    memset(&s_sub_ord, 0, sizeof s_sub_ord);
    const xiaotai_rtc_tirtc_config_t refuse_cfg = {.opus_16k = true};
    const xiaotai_rtc_backend_t b2 = xiaotai_rtc_tirtc(&refuse_cfg);
    CHECK(b2.ops->start(b2.self, &options, &ord_up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);
    fake_tirtc.cbs->on_conn_accepted(CONN(0x6102));
    CHECK(fake_tirtc.cbs->on_subscribe_audio(CONN(0x6102), 10U) == 0);
    fake_tirtc.cbs->on_disconnected(CONN(0x6102));
    CHECK(xiaotai_rtc_tirtc_poll() == 3U);
    CHECK(fake_tirtc.disconnects == 1U && s_sub_ord.sub_count == 0U && s_sub_ord.closed_count == 0U);
    CHECK(b2.ops->stop(b2.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);
    b2.ops->uninit(b2.self);

    /* 3. Budget exhaustion with a concurrent subscription:
     *    16 events + 8 commands (= full 24 budget) + 1 subscription, with a 17th
     *    event pushed during delivery -> ordered == 24 MUST call wake_owner(). */
    fake_tirtc_reset();
    s_wakes = 0;
    memset(&s_budget, 0, sizeof s_budget);
    const xiaotai_rtc_tirtc_config_t wake_cfg = {.wake = wake, .opus_16k = true};
    const xiaotai_rtc_backend_t b3 = xiaotai_rtc_tirtc(&wake_cfg);
    const xiaotai_rtc_upcalls_t budget_up = {
        .on_key_request = budget_key, .on_command = budget_cmd, .on_subscription = budget_sub};
    CHECK(b3.ops->start(b3.self, &options, &budget_up, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STARTED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);

    static const uint8_t byte = 1U;
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_QUEUE; ++i)
        fake_tirtc.cbs->on_request_key_frame(CONN(0x6103), (uint8_t)i);
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_COMMAND_QUEUE; ++i)
        fake_tirtc.cbs->on_command(CONN(0x6103), 0x2100U + i, &byte, 1U);
    CHECK(fake_tirtc.cbs->on_subscribe_audio(CONN(0x6103), 10U) == 0);
    s_wakes = 0;
    s_budget.inject_on_key = true;
    const unsigned full_n = xiaotai_rtc_tirtc_poll();
    CHECK(full_n == XIAOTAI_RTC_TIRTC_QUEUE + XIAOTAI_RTC_TIRTC_COMMAND_QUEUE + 1U);
    CHECK(s_budget.keys == XIAOTAI_RTC_TIRTC_QUEUE && s_budget.cmds == XIAOTAI_RTC_TIRTC_COMMAND_QUEUE &&
          s_budget.subs == 1U);
    /* 1 wake from the injected producer event + 1 re-arm wake from full ordered budget. */
    CHECK(s_wakes == 2U);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);
    CHECK(s_budget.keys == XIAOTAI_RTC_TIRTC_QUEUE + 1U);

    /* 4. Under-budget with subscription making total n == 24:
     *    15 events + 8 commands (ordered == 23 < 24) + 1 subscription (n == 24),
     *    with an event injected during on_subscription so s.tail != head at check.
     *    Must NOT spuriously call wake_owner() a second time. */
    memset(&s_budget, 0, sizeof s_budget);
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_QUEUE - 1U; ++i)
        fake_tirtc.cbs->on_request_key_frame(CONN(0x6103), (uint8_t)i);
    for (unsigned i = 0; i < XIAOTAI_RTC_TIRTC_COMMAND_QUEUE; ++i)
        fake_tirtc.cbs->on_command(CONN(0x6103), 0x2200U + i, &byte, 1U);
    CHECK(fake_tirtc.cbs->on_subscribe_audio(CONN(0x6103), 10U) == 0);
    s_wakes = 0;
    s_budget.inject_on_sub = true;
    const unsigned under_n = xiaotai_rtc_tirtc_poll();
    CHECK(under_n == XIAOTAI_RTC_TIRTC_QUEUE + XIAOTAI_RTC_TIRTC_COMMAND_QUEUE);
    CHECK(s_budget.keys == XIAOTAI_RTC_TIRTC_QUEUE - 1U && s_budget.cmds == XIAOTAI_RTC_TIRTC_COMMAND_QUEUE &&
          s_budget.subs == 1U);
    /* Only the 1 wake from the injected producer event; no spurious budget re-arm wake. */
    CHECK(s_wakes == 1U);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);

    CHECK(b3.ops->stop(b3.self, &detail) == XIAOTAI_OK);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    CHECK(xiaotai_rtc_tirtc_poll() == 1U);
    b3.ops->uninit(b3.self);
    (void)xiaotai_rtc_tirtc(NULL);
}
#endif

#if XIAOTAI_TIRTC_FIXED_AUDIO
enum { FIXED_POOL_BYTES = 40384 };

static void check_fixed_pool(bool live)
{
    xiaotai_mem_host_ledger_entry_t entry;
    size_t count;
    CHECK(xiaotai_mem_host_ledger_snapshot(&entry, 1, &count));
    CHECK(count == (live ? 1U : 0U));
    if (live) CHECK(entry.kind == XIAOTAI_MEM_BULK && entry.bytes == FIXED_POOL_BYTES);
}

static void fixed_start_budget(void)
{
    fresh(NULL);
    xiaotai_mem_host_ledger_start();
    const uint32_t before = xiaotai_mem_host_allocations();
    const size_t low[] = {FIXED_POOL_BYTES - 1U, 0};
    for (size_t i = 0; i < sizeof low / sizeof low[0]; ++i) {
        xiaotai_mem_host_set_free(65536, low[i]);
        CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_ERR_NO_MEM);
        CHECK(state() == XIAOTAI_RTC_SESSION_IDLE && !fake_tirtc.log[0]);
        CHECK(xiaotai_mem_host_allocations() == before);
    }

    /* A sufficient snapshot permits an attempt. Init, allocation and start
     * can each still fail. Retry on the same session after every failure. */
    xiaotai_mem_host_set_free(65536, FIXED_POOL_BYTES);
    fake_tirtc.init_result = TIRTC_E_LACK_OF_RESOURCE;
    CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_ERR_NO_MEM);
    CHECK(strstr(fake_tirtc.log, "init") && !fake_tirtc.uninits && xiaotai_mem_host_allocations() == before);
    fake_tirtc.init_result = 0;
    xiaotai_mem_host_fail_nth(1);
    CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_ERR_NO_MEM);
    CHECK(!xiaotai_mem_host_fail_pending() && fake_tirtc.uninits == 1 && !fake_tirtc.cbs);
    check_fixed_pool(false);
    fake_tirtc.start_result = TIRTC_E_LACK_OF_RESOURCE;
    CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_ERR_NO_MEM);
    CHECK(fake_tirtc.uninits == 2 && state() == XIAOTAI_RTC_SESSION_IDLE);
    check_fixed_pool(false);

    fake_tirtc.start_result = 0;
    started();
    check_fixed_pool(true);
    xiaotai_mem_host_set_free(65536, 0);
    CHECK(xiaotai_rtc_session_stop(&s_session) == XIAOTAI_OK);
    check_fixed_pool(true);
    fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
    check_fixed_pool(true);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_IDLE);
    CHECK(fake_tirtc.inits == 3 && fake_tirtc.uninits == 3);
    check_fixed_pool(false);
    CHECK(xiaotai_rtc_session_start(&s_session, &options) == XIAOTAI_ERR_NO_MEM && fake_tirtc.inits == 3);
    xiaotai_mem_host_set_free(65536, FIXED_POOL_BYTES + 1U);
    started();
    stopped();
    check_fixed_pool(false);
}

static unsigned fixed_frames;
static void fixed_frame(void *ctx, const xiaotai_rtc_session_event_t *ev)
{
    (void)ctx;
    if (ev->kind != XIAOTAI_RTC_SESSION_EVENT_FRAME) return;
    CHECK(ev->frame->media == XIAOTAI_RTC_MEDIA_AUDIO && !ev->frame->key && ev->frame->stream == 3);
    CHECK(ev->frame->codec == XIAOTAI_RTC_AUDIO_OPUS_16K && ev->frame->timestamp_ms == 20U * fixed_frames);
    CHECK(ev->size == XIAOTAI_RTC_TIRTC_OPUS_MAX && ev->data[ev->size - 1U] == fixed_frames);
    ++fixed_frames;
}

static void fixed_audio_pair(void)
{
    fake_tirtc_reset();
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(NULL);
    CHECK(b.ops->caps(b.self)->alaw_16k_up_opus_16k_down && !b.ops->caps(b.self)->opus_16k_duplex);
    const xiaotai_rtc_upcalls_t up = {0};
    int detail = 0;
    xiaotai_mem_host_fail_nth(1);
    CHECK(b.ops->start(b.self, &options, &up, &detail) == XIAOTAI_ERR_NO_MEM);
    CHECK(!xiaotai_mem_host_fail_pending() && fake_tirtc.uninits == 1 && !fake_tirtc.cbs);

    const xiaotai_rtc_session_config_t sc = {.backend = b, .observer = fixed_frame};
    CHECK(xiaotai_rtc_session_init(&s_session, &sc) == XIAOTAI_OK);
    started();
    CHECK(xiaotai_rtc_session_dial(&s_session, "peer", "token") == XIAOTAI_OK);
    fake_tirtc.connect_cb(0, CONN(77), fake_tirtc.connect_user);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_TALKING);
    uint8_t bytes[XIAOTAI_RTC_TIRTC_OPUS_MAX + 1] = {0};
    xiaotai_rtc_frame_t f = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = 3, .timestamp_ms = 100,
                             .codec = XIAOTAI_RTC_AUDIO_ALAW_16K};
    CHECK(xiaotai_rtc_session_send(&s_session, &f, bytes, 319) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_rtc_session_send(&s_session, &f, bytes, 321) == XIAOTAI_ERR_INVALID_ARG);
    f.key = true;
    CHECK(xiaotai_rtc_session_send(&s_session, &f, bytes, 320) == XIAOTAI_ERR_INVALID_ARG);
    f.key = false;
    CHECK(!fake_tirtc.sends && xiaotai_rtc_session_send(&s_session, &f, bytes, 320) == XIAOTAI_OK);
    CHECK(fake_tirtc.sent.media == TIRTC_AUDIO_ALAW && fake_tirtc.sent.flags == TIRTC_AUDIOSAMPLE_16K16B1C);
    CHECK(fake_tirtc.sent.length == 320 && fake_tirtc.sent.stream_id == 3 && fake_tirtc.sent.ts == 100);
    f.codec = XIAOTAI_RTC_AUDIO_OPUS_16K;
    CHECK(xiaotai_rtc_session_send(&s_session, &f, bytes, 320) == XIAOTAI_ERR_NOT_SUPPORTED);
    CHECK(fake_tirtc.sends == 1);

    xiaotai_rtc_tirtc_stats_t before, after;
    xiaotai_rtc_tirtc_stats(&before);
    TIRTCFRAMEINFO fi = {.stream_id = 3, .media = TIRTC_AUDIO_ALAW, .flags = TIRTC_AUDIOSAMPLE_16K16B1C,
                         .length = 320};
    fake_tirtc.cbs->on_audio(CONN(77), &fi, bytes);
    fi.media = TIRTC_AUDIO_OPUS;
    fi.flags = TIRTC_AUDIOSAMPLE_8K16B1C;
    fake_tirtc.cbs->on_audio(CONN(77), &fi, bytes);
    fi.flags = TIRTC_AUDIOSAMPLE_16K16B1C;
    fi.length = sizeof bytes;
    fake_tirtc.cbs->on_audio(CONN(77), &fi, bytes);
    fi.length = XIAOTAI_RTC_TIRTC_OPUS_MAX;
    for (unsigned i = 0; i <= XIAOTAI_RTC_TIRTC_QUEUE; ++i) {
        fi.ts = i * 20U;
        bytes[fi.length - 1] = (uint8_t)i;
        fake_tirtc.cbs->on_audio(CONN(77), &fi, bytes);
    }
    CHECK(!fixed_frames && xiaotai_rtc_tirtc_poll() == XIAOTAI_RTC_TIRTC_QUEUE);
    CHECK(fixed_frames == XIAOTAI_RTC_TIRTC_QUEUE);
    xiaotai_rtc_tirtc_stats(&after);
    CHECK(after.audio_rejected == before.audio_rejected + 3U && after.dropped == before.dropped + 1U);
    fake_tirtc.cbs->on_audio(CONN(77), &fi, bytes);
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && fixed_frames == XIAOTAI_RTC_TIRTC_QUEUE + 1U);
    CHECK(xiaotai_rtc_tirtc_poll() == 0);
    fake_tirtc.cbs->on_disconnected(CONN(77)); /* out of order, not a hangup */
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_TALKING);
    CHECK(xiaotai_rtc_session_hangup(&s_session) == XIAOTAI_OK);
    fake_tirtc.cbs->on_disconnected(CONN(77));
    CHECK(xiaotai_rtc_tirtc_poll() == 1 && state() == XIAOTAI_RTC_SESSION_READY);
    stopped();
}
#endif

typedef struct {
    unsigned calls;
    xiaotai_err_t result;
    int detail;
    char body[32];
} Reply;

static void receive_reply(void *ctx, xiaotai_err_t result, int detail, const char *body)
{
    Reply *r = ctx;
    CHECK(!r->calls++ && (!body || *body));
    r->result = result;
    r->detail = detail;
    snprintf(r->body, sizeof r->body, "%s", body ? body : "");
}

static void *race_reply(void *ctx)
{
    fake_tirtc.reply("late", ctx);
    return NULL;
}

static void service_requests(void)
{
    const xiaotai_rtc_backend_t b = xiaotai_rtc_tirtc(NULL);
    const xiaotai_rtc_backend_ops_t *ops = b.ops;
    const xiaotai_rtc_service_request_t request = xiaotai_rtc_service_request_op(ops);
    CHECK(request && ops->ops_version.major == 1 && ops->ops_version.minor == 1 &&
          ops->ops_version.struct_size == sizeof(xiaotai_rtc_backend_v1_1_t));
    const xiaotai_rtc_start_t start = {.device_id = "id", .device_secret = "key", .links = 1};
    const xiaotai_rtc_upcalls_t up = {0};
    int detail = 77;
    Reply r = {0};
    CHECK(request(b.self, "/p", NULL, NULL, receive_reply, &r, &detail) == XIAOTAI_ERR_INVALID_STATE && !detail);
    fake_tirtc_reset();
    fake_tirtc.start_inline = 1;
    CHECK(!ops->start(b.self, &start, &up, &detail));
    CHECK(request(b.self, "/p", NULL, NULL, receive_reply, &r, &detail) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(ops->poll(b.self));
    CHECK(request(b.self, "", NULL, NULL, receive_reply, &r, &detail) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(request(b.self, NULL, NULL, NULL, receive_reply, &r, &detail) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(request(b.self, "/p", NULL, "", receive_reply, &r, &detail) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(request(b.self, "/p", NULL, NULL, NULL, &r, &detail) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(request(b.self, "/p", NULL, NULL, receive_reply, &r, NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(!r.calls && !fake_tirtc.reply && !detail);
    fake_tirtc.inline_body = "answer";
    fake_tirtc.request_result = TIRTC_E_BUSY;
    CHECK(request(b.self, "/p", NULL, NULL, receive_reply, &r, &detail) == XIAOTAI_ERR_BUSY);
    CHECK(detail == TIRTC_E_BUSY && !r.calls);
    const int codes[] = {0, 403, 40100};
    for (unsigned i = 0; i < sizeof codes / sizeof *codes; ++i) {
        r = (Reply){0};
        fake_tirtc.request_result = codes[i];
        CHECK(!request(b.self, "/p", "{}", NULL, receive_reply, &r, &detail) && !detail);
        CHECK(fake_tirtc.device_auth && !fake_tirtc.get && !strcmp(fake_tirtc.path, "/p") &&
              !strcmp(fake_tirtc.body, "{}"));
        CHECK(r.calls == 1 && r.detail == codes[i] && !strcmp(r.body, "answer"));
        CHECK(r.result == (codes[i] ? XIAOTAI_ERR_INVALID_RESPONSE : XIAOTAI_OK));
    }
    /* The device notification can succeed without any SDK callback. No
     * poll or clock advance should be needed, even beyond the slot count. */
    fake_tirtc.request_result = 0;
    for (unsigned i = 0; i < 13; ++i) {
        fake_tirtc.inline_body = i == 1 ? "" : NULL;
        fake_tirtc.inline_null = i == 2;
        r = (Reply){0};
        CHECK(!request(b.self, "/v1/wxvoip/reject", "{}", NULL, receive_reply, &r, &detail));
        CHECK(fake_tirtc.device_auth && !fake_tirtc.get && !detail);
        CHECK(r.calls == 1 && !r.result && !r.detail && !*r.body);
        fake_tirtc.reply("late", fake_tirtc.reply_ctx);
        CHECK(r.calls == 1);
    }
    fake_tirtc.request_result = TIRTC_E_HTTP_TIMEOUT;
    r = (Reply){0};
    CHECK(request(b.self, "/v1/wxvoip/reject", "{}", NULL, receive_reply, &r, &detail) == XIAOTAI_ERR_TIMEOUT);
    CHECK(detail == TIRTC_E_HTTP_TIMEOUT && !r.calls);
    fake_tirtc.request_result = 0;
    r = (Reply){0};
    CHECK(!request(b.self, "/g", NULL, "client", receive_reply, &r, &detail));
    CHECK(fake_tirtc.get && !strcmp(fake_tirtc.token, "client") && !r.calls);
    fake_tirtc.reply("", fake_tirtc.reply_ctx);
    fake_tirtc.reply("duplicate", fake_tirtc.reply_ctx);
    CHECK(r.calls == 1 && !r.result && !r.detail && !*r.body);

    r = (Reply){0};
    CHECK(!request(b.self, "/async", "{}", NULL, receive_reply, &r, &detail) && !r.calls);
    fake_tirtc.reply("accepted", fake_tirtc.reply_ctx);
    CHECK(r.calls == 1 && !r.result && !r.detail && !strcmp(r.body, "accepted"));

    r = (Reply){0};
    CHECK(!request(b.self, "/silent", NULL, NULL, receive_reply, &r, &detail));
    xiaotai_os_host_advance_us(31000000);
    (void)ops->poll(b.self);
    fake_tirtc.reply("expired", fake_tirtc.reply_ctx);
    CHECK(r.calls == 1 && r.result == XIAOTAI_ERR_TIMEOUT && !r.detail && !*r.body);

    void *old = NULL;
    for (unsigned i = 0; i < 20; ++i) {
        if (i) {
            fake_tirtc_reset();
            fake_tirtc.start_inline = 1;
            CHECK(!ops->start(b.self, &start, &up, &detail) && ops->poll(b.self));
        }
        Reply a = {0}, other = {0};
        CHECK(!request(b.self, "/a", NULL, NULL, receive_reply, &a, &detail));
        if (old) fake_tirtc.reply("old", old);
        CHECK(!request(b.self, "/b", NULL, NULL, receive_reply, &other, &detail));
        old = fake_tirtc.reply_ctx;
        pthread_t thread;
        if (i >= 3) CHECK(!pthread_create(&thread, NULL, race_reply, old));
        if (i != 1 && i != 2) {
            CHECK(!ops->stop(b.self, &detail));
            CHECK(a.calls == 1);
        }
        fake_tirtc.cbs->on_event(TIRTC_EVENT_SYS_STOPPED, NULL, 0);
        CHECK(request(b.self, "/p", NULL, NULL, receive_reply, &r, &detail) == XIAOTAI_ERR_INVALID_STATE);
        if (i != 2) (void)ops->poll(b.self);
        ops->uninit(b.self);
        CHECK(fake_tirtc.uninits == 1 && a.calls == 1 && a.result == XIAOTAI_ERR_INVALID_STATE &&
              !a.detail && !*a.body);
        if (i >= 3) CHECK(!pthread_join(thread, NULL));
        fake_tirtc.reply("stale", old);
        CHECK(other.calls == 1 && !other.detail);
        CHECK((other.result == XIAOTAI_ERR_INVALID_STATE && !*other.body) ||
              (i >= 3 && !other.result && !strcmp(other.body, "late")));
    }
}

int main(void)
{
#if XIAOTAI_TIRTC_FIXED_AUDIO
    xiaotai_mem_host_set_free(65536, 65536);
#endif
    error_codes();
    opt_in_failures();
    start_order();
    log_callback_and_text_options();
    one_call();
    external_send_buffer();
    video_burst();
    inbound_and_overflow();
    failures_and_once_only();
    jitter_policy_and_probe();
    services();
    inbound_accepted();
    live_view();
    audio_chunking_and_limits();
    subscription_isolated_from_media_burst();
    subscription_order_and_refused_filter();
    concurrent_callbacks_and_stats();
    bounded_refill(false);
    stopped_when_full();
    producers_during_stop();
    late_stop_at_release();
    stopped_before_poll();
    stop_admission();
    service_requests();
#if XIAOTAI_TIRTC_FIXED_AUDIO
    fixed_audio_pair();
    fixed_start_budget();
#endif
#ifdef TIRTC_TEST_WRAP
    stop_while_reserved();
#endif
#if XIAOTAI_RTC_EXTENDED_SDK
    bounded_refill(true);
    full_duplex_media();
    opus_16k_subscription_order_and_wake_budget();
#endif
#if defined(XIAOTAI_TIRTC_HAS_JITTER) && (XIAOTAI_TIRTC_HAS_JITTER == 0)
    printf("net_rtc_tirtc (XIAOTAI_TIRTC_HAS_JITTER=0): all checks passed\n");
#elif defined(XIAOTAI_TIRTC_HAS_JITTER) && (XIAOTAI_TIRTC_HAS_JITTER == 1)
    printf("net_rtc_tirtc (XIAOTAI_TIRTC_HAS_JITTER=1): all checks passed\n");
#elif defined(FAKE_TIRTC_NO_JITTER)
    printf("net_rtc_tirtc (package without the jitter-buffer call): all checks passed\n");
#else
    printf("net_rtc_tirtc: all checks passed\n");
#endif
    return 0;
}
