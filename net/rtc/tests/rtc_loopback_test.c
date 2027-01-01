// SPDX-License-Identifier: MIT
/* The loopback backend under the session core: inline answers, a held answer,
 * a refusal, a held close, a peer hang-up and frames coming back. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/rtc_loopback.h"
#include "xiaotai/rtc_session.h"

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

static unsigned s_events[XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST + 1];
static uint8_t s_key_stream;
static xiaotai_rtc_end_t s_reason;
static xiaotai_rtc_frame_t s_frame;
static size_t s_size;

static void observe(void *ctx, const xiaotai_rtc_session_event_t *event)
{
    (void)ctx;
    ++s_events[event->kind];
    if (event->kind == XIAOTAI_RTC_SESSION_EVENT_ENDED) s_reason = event->reason;
    if (event->kind == XIAOTAI_RTC_SESSION_EVENT_FRAME) {
        s_frame = *event->frame;
        s_size = event->size;
    }
    if (event->kind == XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST) s_key_stream = event->stream;
}

int main(void)
{
    xiaotai_rtc_loopback_t lb;
    const xiaotai_rtc_backend_t backend = xiaotai_rtc_loopback(&lb);
    CHECK(xiaotai_rtc_backend_valid(&backend));
    CHECK(!xiaotai_rtc_backend_valid(&(xiaotai_rtc_backend_t){0}));
    CHECK(xiaotai_rtc_loopback(NULL).ops == NULL);
    CHECK(!xiaotai_rtc_loopback_answer(&lb) && !xiaotai_rtc_loopback_close(&lb) &&
          !xiaotai_rtc_loopback_peer_hangup(&lb) && !xiaotai_rtc_loopback_peer_request_key(&lb, 1));

    xiaotai_rtc_session_t s;
    const xiaotai_rtc_session_config_t config = {.backend = backend, .observer = observe};
    CHECK(xiaotai_rtc_session_init(&s, &config) == XIAOTAI_OK);
    const xiaotai_rtc_start_t options = {.device_id = "dev", .links = 1};
    CHECK(xiaotai_rtc_session_start(&s, &options) == XIAOTAI_OK);
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_READY] == 1 && lb.started);

    /* Inline: connected, one frame back, local hang-up closes at once. */
    CHECK(xiaotai_rtc_session_dial(&s, "peer", NULL) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_TALKING && lb.live);
    int detail = 0;
    CHECK(backend.ops->subscribe_video && !backend.ops->subscribe_video(&lb, lb.live, 1, true, &detail));
    CHECK(backend.ops->subscribe_video(&lb, 0, 1, false, &detail) == XIAOTAI_ERR_INVALID_STATE);
    const uint8_t pcm[4] = {1, 2, 3, 4};
    const xiaotai_rtc_frame_t frame = {.media = XIAOTAI_RTC_MEDIA_AUDIO};
    CHECK(xiaotai_rtc_session_send(&s, &frame, pcm, sizeof pcm) == XIAOTAI_OK);
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_FRAME] == 1 && lb.frames == 1);
    /* Video: H.264 and MJPEG come back with codec and key flag, of any size
     * inline; no codec or an unknown one is not carried. */
    const xiaotai_rtc_caps_t *caps = backend.ops->caps(backend.self);
    CHECK(caps->video && caps->video_codecs == (XIAOTAI_RTC_VIDEO_BIT(XIAOTAI_RTC_VIDEO_H264) |
                                                XIAOTAI_RTC_VIDEO_BIT(XIAOTAI_RTC_VIDEO_MJPEG)));
    static uint8_t picture[4096];
    xiaotai_rtc_frame_t video = {.media = XIAOTAI_RTC_MEDIA_VIDEO, .stream = 1, .key = true,
                                 .timestamp_ms = 40, .codec = XIAOTAI_RTC_VIDEO_H264};
    CHECK(xiaotai_rtc_session_send(&s, &video, picture, sizeof picture) == XIAOTAI_OK);
    CHECK(s_frame.media == XIAOTAI_RTC_MEDIA_VIDEO && s_frame.codec == XIAOTAI_RTC_VIDEO_H264 && s_frame.key &&
          s_frame.stream == 1 && s_frame.timestamp_ms == 40 && s_size == sizeof picture);
    video.codec = XIAOTAI_RTC_VIDEO_MJPEG;
    video.key = false;
    CHECK(xiaotai_rtc_session_send(&s, &video, picture, 100) == XIAOTAI_OK);
    CHECK(s_frame.codec == XIAOTAI_RTC_VIDEO_MJPEG && !s_frame.key && s_size == 100);
    video.codec = XIAOTAI_RTC_VIDEO_H265;
    CHECK(xiaotai_rtc_session_send(&s, &video, picture, 100) == XIAOTAI_ERR_NOT_SUPPORTED);
    video.codec = XIAOTAI_RTC_VIDEO_NONE;
    CHECK(xiaotai_rtc_session_send(&s, &video, picture, 100) == XIAOTAI_ERR_NOT_SUPPORTED);
    video.codec = 7;
    CHECK(xiaotai_rtc_session_send(&s, &video, picture, 100) == XIAOTAI_ERR_NOT_SUPPORTED);
    CHECK(lb.video_frames == 2 && s_events[XIAOTAI_RTC_SESSION_EVENT_FRAME] == 3);
    /* Deferred, a frame holds at most XIAOTAI_RTC_LOOPBACK_FRAME_MAX bytes. */
    lb.defer_frames = true;
    video.codec = XIAOTAI_RTC_VIDEO_H264;
    CHECK(xiaotai_rtc_session_send(&s, &video, picture, sizeof picture) == XIAOTAI_ERR_INVALID_SIZE);
    lb.defer_frames = false;
    /* Key-frame requests: ours reflects back as the peer asking, and the
     * peer can ask by itself; both counted, on the stream asked. */
    CHECK(caps->key_requests);
    xiaotai_rtc_session_stats_t ks0;
    xiaotai_rtc_session_stats(&s, &ks0);
    CHECK(xiaotai_rtc_session_request_key(&s, 1) == XIAOTAI_OK && lb.key_requests == 1);
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST] == 1 && s_key_stream == 1);
    CHECK(xiaotai_rtc_loopback_peer_request_key(&lb, 3) && s_key_stream == 3);
    xiaotai_rtc_session_stats_t ks1;
    xiaotai_rtc_session_stats(&s, &ks1);
    CHECK(ks1.key_requests_out == ks0.key_requests_out + 1U && ks1.key_requests_in == ks0.key_requests_in + 2U);
    CHECK(xiaotai_rtc_session_request_key(NULL, 1) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY && s_reason == XIAOTAI_RTC_END_LOCAL);
    /* Not in a call: refused, the peer cannot ask. */
    CHECK(xiaotai_rtc_session_request_key(&s, 1) == XIAOTAI_ERR_INVALID_STATE && lb.key_requests == 1);
    CHECK(!xiaotai_rtc_loopback_peer_request_key(&lb, 1));
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_KEY_REQUEST] == 2);

    /* Held answer: dialing until answered; a cancel withdraws it. */
    lb.hold_answer = true;
    CHECK(xiaotai_rtc_session_dial(&s, "peer", "t") == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_DIALING && lb.pending_request);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY && !lb.pending_request);
    CHECK(xiaotai_rtc_session_dial(&s, "peer", NULL) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_loopback_answer(&lb));
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_TALKING);

    /* Peer hang-up with a held close: hanging up until closed. */
    lb.hold_close = true;
    CHECK(xiaotai_rtc_loopback_peer_hangup(&lb));
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_HANGING_UP);
    CHECK(xiaotai_rtc_loopback_close(&lb));
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY && s_reason == XIAOTAI_RTC_END_REMOTE);

    /* Deferred frames: held until the poll, BUSY when the queue is full,
     * dropped with their connection. */
    lb.hold_answer = lb.hold_close = false;
    lb.defer_frames = true;
    CHECK(xiaotai_rtc_session_needs_poll(&s));
    CHECK(xiaotai_rtc_session_dial(&s, "peer", NULL) == XIAOTAI_OK);
    const unsigned frames_before = s_events[XIAOTAI_RTC_SESSION_EVENT_FRAME];
    for (unsigned i = 0; i < XIAOTAI_RTC_LOOPBACK_QUEUE; ++i)
        CHECK(xiaotai_rtc_session_send(&s, &frame, pcm, sizeof pcm) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_send(&s, &frame, pcm, sizeof pcm) == XIAOTAI_ERR_BUSY);
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_FRAME] == frames_before);
    CHECK(xiaotai_rtc_session_poll(&s) == XIAOTAI_RTC_LOOPBACK_QUEUE && lb.polled == XIAOTAI_RTC_LOOPBACK_QUEUE);
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_FRAME] == frames_before + XIAOTAI_RTC_LOOPBACK_QUEUE);
    CHECK(xiaotai_rtc_session_poll(&s) == 0);
    CHECK(xiaotai_rtc_session_send(&s, &frame, pcm, sizeof pcm) == XIAOTAI_OK && lb.queued == 1);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_OK && lb.queued == 0 && lb.dropped == 1);
    CHECK(xiaotai_rtc_session_poll(&s) == 0 &&
          s_events[XIAOTAI_RTC_SESSION_EVENT_FRAME] == frames_before + XIAOTAI_RTC_LOOPBACK_QUEUE);
    lb.defer_frames = false;

    /* Refusal. */
    lb.refuse = XIAOTAI_RTC_END_REFUSED;
    CHECK(xiaotai_rtc_session_dial(&s, "peer", NULL) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY && s_reason == XIAOTAI_RTC_END_REFUSED);

    CHECK(xiaotai_rtc_session_stop(&s) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_IDLE && !lb.started && !lb.up);
    CHECK(xiaotai_rtc_session_poll(&s) == 0); /* idle: nothing to poll */
    xiaotai_rtc_session_stats_t stats;
    xiaotai_rtc_session_stats(&s, &stats);
    CHECK(stats.stray == 0 && stats.ended == 5 && lb.connects == 5);
    puts("net_rtc_loopback: ok");
    return 0;
}
