// SPDX-License-Identifier: MIT
/* Board check of the signaling base, entirely on the device, with no broker,
 * no RTC service and no call:
 *   - the envelope classifier (net/signaling, xiaotai/signal_scan.h) on a
 *     fragmented unbind, a plain envelope and a refused one;
 *   - presence (xiaotai/presence.h) creates and destroys its client through
 *     the port's stock esp-mqtt backend (port/esp-idf/mqtt.c) without starting
 *     it, so nothing connects;
 *   - the RTC session core (net/rtc, xiaotai/rtc_session.h) runs a whole call
 *     over the loopback backend (xiaotai/rtc_loopback.h): start, dial, one
 *     frame echoed back, hang up, stop.
 * And the call check reads what the call module (core/call) did during the
 * desk's self-test: the arbitration it ran over the same loopback; the AI
 * chat check what the AI chat (core/ai_chat) did in the same script and the
 * two AI lines the status screen shows. */
#include "signaling_check.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/presence.h"
#include "xiaotai/ai_chat.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_status.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include "xiaotai/protocol.h"
#include "xiaotai/rtc_loopback.h"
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
    static xiaotai_rtc_loopback_t loopback;
    static xiaotai_rtc_session_t session;
    observed_t seen = {0};
    const xiaotai_rtc_session_config_t config = {
        .backend = xiaotai_rtc_loopback(&loopback), .observer = observe, .ctx = &seen};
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
    printf("signaling check: rtc session over loopback: %s while talking, ends %s, events ready %u connected %u frame %u "
           "ended %u stopped %u, stray %" PRIu32 "\n",
           xiaotai_rtc_session_state_name(talking),
           xiaotai_rtc_session_state_name(xiaotai_rtc_session_state(&session)), seen.ready, seen.connected,
           seen.frames, seen.ended, seen.stopped, stats.stray);
    return failures;
}

unsigned signaling_check(void) { return scan_check() + presence_check() + rtc_check(); }

/* ------------------------------------------------------------ call check */

static xiaotai_call_status_t s_call;
static xiaotai_signal_t s_read;

static void read_call(void *ctx)
{
    (void)ctx;
    xiaotai_call_status(&s_call);
    xiaotai_signal_give(&s_read);
}

unsigned call_check(void)
{
    if (xiaotai_signal_init(&s_read) != XIAOTAI_OK || xiaotai_run(read_call, NULL) != XIAOTAI_OK ||
        !xiaotai_signal_take(&s_read, 2000)) {
        printf("call check: status not read\n");
        return 1;
    }
    const xiaotai_call_status_t *c = &s_call;
    printf("call check: state %s, announced %" PRIu32 " (waiting notices %" PRIu32 ", busy refused %" PRIu32
           "), connected %" PRIu32 ", ended %" PRIu32 ", last end %s, stale %" PRIu32 "/%" PRIu32
           ", notices retried %" PRIu32 " lost %" PRIu32 "\n",
           xiaotai_call_state_name(c->state), c->announced, c->waiting_notices, c->busy_refused, c->connected,
           c->ended, xiaotai_call_end_name(c->last_end), c->stale_calls, c->stale_events, c->notices_retried,
           c->notices_lost);
    unsigned failures = 0;
    /* The self-test: two calls waited during the AI (one rejected, one
     * answered), a second call was refused, one rang into an idle device and
     * was missed. */
    if (c->state != XIAOTAI_CALL_IDLE || c->ended != c->announced + c->dialled) ++failures;
    if (c->announced != 3 || c->waiting_notices != 2 || c->busy_refused != 1 || c->connected != 1) ++failures;
    if (c->last_end != XIAOTAI_CALL_END_MISSED || c->notices_lost || c->stale_events) ++failures;
    return failures;
}

/* --------------------------------------------------------- ai chat check */

static xiaotai_ai_chat_status_t s_chat;

static void read_chat(void *ctx)
{
    (void)ctx;
    xiaotai_ai_chat_status(&s_chat);
    xiaotai_signal_give(&s_read);
}

unsigned ai_chat_check(void)
{
    if (xiaotai_signal_init(&s_read) != XIAOTAI_OK || xiaotai_run(read_chat, NULL) != XIAOTAI_OK ||
        !xiaotai_signal_take(&s_read, 2000)) {
        printf("ai chat check: status not read\n");
        return 1;
    }
    const xiaotai_ai_chat_status_t *a = &s_chat;
    printf("ai chat check: state %s%s, chats %" PRIu32 ", turns %" PRIu32 ", sentences %" PRIu32 ", emotions %" PRIu32
           " (last %s), preempted %" PRIu32 ", busy refused %" PRIu32 ", events lost %" PRIu32 "\n",
           xiaotai_ai_chat_state_name(a->state), a->holds_audio ? " holding the audio" : "", a->chats, a->turns,
           a->sentences, a->emotions, a->emotion, a->preempted, a->busy_refused, a->events_lost);
    xiaotai_desk_status_t status;
    xiaotai_desk_status_get(&status);
    xiaotai_desk_status_line_t lines[XIAOTAI_DESK_STATUS_LINES];
    xiaotai_desk_status_lines(&status, lines);
    printf("ai chat check: screen lines \"%s\" / \"%s\"\n", lines[7].text, lines[8].text);
    unsigned failures = 0;
    /* The self-test: one chat, one turn of two sentences with one emotion;
     * the call answered while it spoke took its audio (one preemption), the
     * AI could not come back during the call (one refusal) and resumed after. */
    if (a->state != XIAOTAI_AI_CHAT_LISTENING || !a->holds_audio || a->events_lost) ++failures;
    if (a->chats != 1 || a->turns != 1 || a->sentences != 2 || a->emotions != 1) ++failures;
    if (a->preempted != 1 || a->busy_refused != 1 || strcmp(a->subtitle, XIAOTAI_DESK_AI_HELP)) ++failures;
    if (strcmp(lines[7].text, "AI LISTENING  HAPPY") || strcmp(lines[8].text, "SAYS HOW CAN I HELP?")) ++failures;
    return failures;
}

unsigned protocol_check(const char *board, const char *revision)
{
    xiaotai_firmware_t firmware;
    xiaotai_firmware(&firmware);
    xiaotai_protocol_frame_t frame;
    memset(&frame, 0, sizeof frame);
    frame.kind = XIAOTAI_PROTOCOL_DEVICE_PROFILE;
    xiaotai_protocol_profile_t *p = &frame.u.profile;
    snprintf(p->chip_model, sizeof p->chip_model, "%s", firmware.chip ? firmware.chip : "");
    snprintf(p->board_model, sizeof p->board_model, "%s", board);
    snprintf(p->hw_rev, sizeof p->hw_rev, "%s", revision ? revision : "");
    snprintf(p->firmware_family, sizeof p->firmware_family, "xiaotai");
    /* A version that is not major.minor.patch[-rc.N|-dev] (a development
     * build's own text) goes as 0.0.0, a development build. */
    char core[XIAOTAI_PROTOCOL_VERSION_MAX];
    uint32_t build = XIAOTAI_PROTOCOL_BUILD_DEV;
    const bool versioned =
        firmware.version && xiaotai_protocol_version(firmware.version, core, sizeof core, &build) == XIAOTAI_OK;
    snprintf(p->firmware_version, sizeof p->firmware_version, "%s", versioned ? core : "0.0.0");
    p->has_build = true;
    p->build_number = build;
    char json[XIAOTAI_PROTOCOL_FRAME_MAX];
    size_t length = 0;
    unsigned failures = 0;
    xiaotai_protocol_frame_t back;
    const xiaotai_err_t written = xiaotai_protocol_write(&frame, json, sizeof json, &length);
    const xiaotai_err_t parsed = xiaotai_protocol_parse(json, length, &back);
    if (written != XIAOTAI_OK || parsed != XIAOTAI_OK || memcmp(&back, &frame, sizeof back)) ++failures;
    printf("protocol check: device profile %s (%u bytes, write 0x%x, parse back 0x%x, %s)%s\n", json,
           (unsigned)length, (unsigned)written, (unsigned)parsed, failures ? "differs" : "same",
           versioned ? "" : ", version text not x.y.z: sent as a development build");
    /* A frame the board refuses: a caption with a word the service does not have. */
    static const char bad[] = "{\"type\":\"ai.caption\",\"text\":\"hi\",\"is_final\":true,\"emotion\":\"angry\"}";
    if (xiaotai_protocol_parse(bad, sizeof bad - 1U, &back) != XIAOTAI_ERR_INVALID_ARG) ++failures;
    return failures;
}
