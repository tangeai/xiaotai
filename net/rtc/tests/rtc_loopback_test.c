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

static unsigned s_events[5];
static xiaotai_rtc_end_t s_reason;

static void observe(void *ctx, const xiaotai_rtc_session_event_t *event)
{
    (void)ctx;
    ++s_events[event->kind];
    if (event->kind == XIAOTAI_RTC_SESSION_EVENT_ENDED) s_reason = event->reason;
}

int main(void)
{
    xiaotai_rtc_loopback_t lb;
    const xiaotai_rtc_backend_t backend = xiaotai_rtc_loopback(&lb);
    CHECK(xiaotai_rtc_backend_valid(&backend));
    CHECK(!xiaotai_rtc_backend_valid(&(xiaotai_rtc_backend_t){0}));
    CHECK(xiaotai_rtc_loopback(NULL).ops == NULL);
    CHECK(!xiaotai_rtc_loopback_answer(&lb) && !xiaotai_rtc_loopback_close(&lb) &&
          !xiaotai_rtc_loopback_peer_hangup(&lb));

    xiaotai_rtc_session_t s;
    const xiaotai_rtc_session_config_t config = {.backend = backend, .observer = observe};
    CHECK(xiaotai_rtc_session_init(&s, &config) == XIAOTAI_OK);
    const xiaotai_rtc_start_t options = {.device_id = "dev", .links = 1};
    CHECK(xiaotai_rtc_session_start(&s, &options) == XIAOTAI_OK);
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_READY] == 1 && lb.started);

    /* Inline: connected, one frame back, local hang-up closes at once. */
    CHECK(xiaotai_rtc_session_dial(&s, "peer", NULL) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_TALKING && lb.live);
    const uint8_t pcm[4] = {1, 2, 3, 4};
    const xiaotai_rtc_frame_t frame = {.media = XIAOTAI_RTC_MEDIA_AUDIO};
    CHECK(xiaotai_rtc_session_send(&s, &frame, pcm, sizeof pcm) == XIAOTAI_OK);
    CHECK(s_events[XIAOTAI_RTC_SESSION_EVENT_FRAME] == 1 && lb.frames == 1);
    CHECK(xiaotai_rtc_session_hangup(&s) == XIAOTAI_OK);
    CHECK(xiaotai_rtc_session_state(&s) == XIAOTAI_RTC_SESSION_READY && s_reason == XIAOTAI_RTC_END_LOCAL);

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
