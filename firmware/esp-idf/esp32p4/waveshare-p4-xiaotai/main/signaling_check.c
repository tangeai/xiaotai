// SPDX-License-Identifier: MIT
/* Board check of the signaling base, entirely on the device, with no broker,
 * no RTC service and no call:
 *   - the envelope classifier (net/signaling, xiaotai/signal_scan.h) on a
 *     fragmented unbind, a plain envelope and a refused one;
 *   - presence (xiaotai/presence.h) creates and destroys its client through
 *     the port's stock esp-mqtt backend (port/esp-idf/mqtt.c) without starting
 *     it, so nothing connects;
 *   - the RTC session core (net/rtc, xiaotai/rtc_session.h) runs a whole call
 *     over a loopback backend here that answers every downcall inline: start,
 *     dial, one frame echoed back, hang up, stop. */
#include "signaling_check.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/presence.h"
#include "xiaotai/rtc_session.h"
#include "xiaotai/signal_scan.h"

static unsigned scan_check(void)
{
    static const struct {
        const char *text;
        size_t cut;
        bool valid, unbind;
    } cases[] = {
        {"{\"type\":\"unbind\",\"channel\":\"c\"}", 11, true, true},
        {"{\"ty\\u0070e\":\"call\"}", 6, true, false},
        {"{\"type\":5}", 4, false, false},
    };
    unsigned failures = 0;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        xiaotai_signal_scan_t scan = {0};
        const size_t size = strlen(cases[i].text);
        xiaotai_signal_scan_feed(&scan, cases[i].text, cases[i].cut);
        xiaotai_signal_scan_feed(&scan, cases[i].text + cases[i].cut, size - cases[i].cut);
        if (xiaotai_signal_scan_valid(&scan) != cases[i].valid ||
            xiaotai_signal_scan_unbind(&scan) != cases[i].unbind)
            ++failures;
    }
    printf("signaling check: envelope scan %u/%u\n", (unsigned)(sizeof cases / sizeof cases[0]) - failures,
           (unsigned)(sizeof cases / sizeof cases[0]));
    return failures;
}

static unsigned presence_check(void)
{
    /* A name that never resolves; the client is never started. */
    const xiaotai_presence_config_t config = {
        .uri = "mqtt://presence.invalid", .client_id = "board-check",
        .status_topic = "check/status", .signal_topic = "check/signal",
    };
    xiaotai_presence_t *presence = NULL;
    const xiaotai_err_t created = xiaotai_presence_create(&config, &presence);
    const xiaotai_err_t idle = created == XIAOTAI_OK ? xiaotai_presence_heartbeat(presence) : XIAOTAI_FAIL;
    xiaotai_presence_stats_t stats = {0};
    xiaotai_presence_stats(presence, &stats);
    const xiaotai_err_t destroyed = xiaotai_presence_destroy(presence);
    printf("signaling check: presence create 0x%x, heartbeat before start 0x%x, destroy 0x%x, connected %u\n",
           (unsigned)created, (unsigned)idle, (unsigned)destroyed, (unsigned)stats.connected);
    unsigned failures = 0;
    if (created != XIAOTAI_OK || destroyed != XIAOTAI_OK) ++failures;
    if (idle != XIAOTAI_ERR_INVALID_STATE || stats.connected) ++failures;
    return failures;
}

/* ------------------------------------------------- loopback RTC backend */

typedef struct {
    const xiaotai_rtc_upcalls_t *up;
    bool started;
} loopback_t;

static const xiaotai_rtc_caps_t LOOPBACK_CAPS = {.name = "board loopback"};

static const xiaotai_rtc_caps_t *loop_caps(void *self)
{
    (void)self;
    return &LOOPBACK_CAPS;
}

static xiaotai_err_t loop_start(void *self, const xiaotai_rtc_start_t *options, const xiaotai_rtc_upcalls_t *up,
                                int *detail)
{
    (void)options;
    loopback_t *l = self;
    *detail = 0;
    l->up = up;
    l->started = true;
    up->on_system(up->ctx, XIAOTAI_RTC_SYSTEM_STARTED, 0);
    return XIAOTAI_OK;
}

static xiaotai_err_t loop_stop(void *self, int *detail)
{
    loopback_t *l = self;
    *detail = 0;
    if (!l->started) return XIAOTAI_ERR_INVALID_STATE;
    l->started = false;
    l->up->on_system(l->up->ctx, XIAOTAI_RTC_SYSTEM_STOPPED, 0);
    return XIAOTAI_OK;
}

static void loop_uninit(void *self) { ((loopback_t *)self)->up = NULL; }

static xiaotai_err_t loop_connect(void *self, const char *peer, const char *token, uint32_t request, int *detail)
{
    (void)peer;
    (void)token;
    loopback_t *l = self;
    *detail = 0;
    l->up->on_connected(l->up->ctx, request, (xiaotai_rtc_conn_t)1, XIAOTAI_RTC_END_NONE, 0);
    return XIAOTAI_OK;
}

static xiaotai_err_t loop_disconnect(void *self, xiaotai_rtc_conn_t conn, int *detail)
{
    loopback_t *l = self;
    *detail = 0;
    l->up->on_closed(l->up->ctx, conn);
    return XIAOTAI_OK;
}

static xiaotai_err_t loop_send(void *self, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *frame,
                               const uint8_t *data, size_t size, int *detail)
{
    loopback_t *l = self;
    *detail = 0;
    l->up->on_frame(l->up->ctx, conn, frame, data, size);
    return XIAOTAI_OK;
}

static const xiaotai_rtc_backend_ops_t LOOPBACK_OPS = {
    .caps = loop_caps, .start = loop_start, .stop = loop_stop, .uninit = loop_uninit,
    .connect = loop_connect, .disconnect = loop_disconnect, .send = loop_send,
};

typedef struct {
    unsigned ready, connected, ended, stopped, frames;
    xiaotai_rtc_end_t reason;
} observed_t;

static void observe(void *ctx, const xiaotai_rtc_session_event_t *event)
{
    observed_t *o = ctx;
    switch (event->kind) {
    case XIAOTAI_RTC_SESSION_EVENT_READY: ++o->ready; break;
    case XIAOTAI_RTC_SESSION_EVENT_CONNECTED: ++o->connected; break;
    case XIAOTAI_RTC_SESSION_EVENT_ENDED: ++o->ended; o->reason = event->reason; break;
    case XIAOTAI_RTC_SESSION_EVENT_STOPPED: ++o->stopped; break;
    case XIAOTAI_RTC_SESSION_EVENT_FRAME: ++o->frames; break;
    }
}

static unsigned rtc_check(void)
{
    static loopback_t loopback;
    static xiaotai_rtc_session_t session;
    observed_t seen = {0};
    const xiaotai_rtc_session_config_t config = {
        .backend = {.ops = &LOOPBACK_OPS, .self = &loopback}, .observer = observe, .ctx = &seen};
    const xiaotai_rtc_start_t options = {.device_id = "board-check", .links = 1};
    static const uint8_t PCM[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    const xiaotai_rtc_frame_t frame = {.media = XIAOTAI_RTC_MEDIA_AUDIO};
    xiaotai_err_t steps[6];
    steps[0] = xiaotai_rtc_session_init(&session, &config);
    steps[1] = xiaotai_rtc_session_start(&session, &options);
    steps[2] = xiaotai_rtc_session_dial(&session, "loopback", NULL);
    const xiaotai_rtc_session_state_t talking = xiaotai_rtc_session_state(&session);
    steps[3] = xiaotai_rtc_session_send(&session, &frame, PCM, sizeof PCM);
    steps[4] = xiaotai_rtc_session_hangup(&session);
    steps[5] = xiaotai_rtc_session_stop(&session);
    xiaotai_rtc_session_stats_t stats;
    xiaotai_rtc_session_stats(&session, &stats);
    unsigned failures = 0;
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; ++i)
        if (steps[i] != XIAOTAI_OK) ++failures;
    if (talking != XIAOTAI_RTC_SESSION_TALKING || xiaotai_rtc_session_state(&session) != XIAOTAI_RTC_SESSION_IDLE)
        ++failures;
    if (seen.ready != 1 || seen.connected != 1 || seen.ended != 1 || seen.stopped != 1 || seen.frames != 1 ||
        seen.reason != XIAOTAI_RTC_END_LOCAL)
        ++failures;
    if (stats.frames_out != 1 || stats.frames_in != 1 || stats.stray != 0) ++failures;
    printf("signaling check: rtc session over %s: %s while talking, ends %s, events ready %u connected %u frame %u "
           "ended %u stopped %u, stray %" PRIu32 "\n",
           LOOPBACK_CAPS.name, xiaotai_rtc_session_state_name(talking),
           xiaotai_rtc_session_state_name(xiaotai_rtc_session_state(&session)), seen.ready, seen.connected,
           seen.frames, seen.ended, seen.stopped, stats.stray);
    return failures;
}

unsigned signaling_check(void) { return scan_check() + presence_check() + rtc_check(); }
