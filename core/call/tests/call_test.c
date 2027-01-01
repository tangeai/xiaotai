// SPDX-License-Identifier: MIT
/* Call module over the offline simulator on the real framework: the audio
 * lease, phone-like call waiting during an AI session (accept ends the AI,
 * reject keeps it), refused concurrent sessions, stale generations and late
 * RTC results, missed calls, presence going offline, preemption, and ends
 * that are not lost while the framework queue is full; and the media of a
 * call end to end: a 16 kHz tone sent frame by frame, PCMA 8 kHz over the
 * loopback with frames held until the poll timer delivers them, decoded back
 * to 16 kHz, and nothing delivered once the call ended. */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/call.h"
#include "xiaotai/framework.h"
#include "xiaotai/media.h"
#include "xiaotai/port/os.h"
#include "xiaotai/presence.h"
#include "../../internal/cloud_sim.h"

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

#define RING_MS 150U
#define FILLER "test.filler"

typedef struct {
    char name[24];
    int32_t value;
    char text[sizeof(((xiaotai_args_t *)0)->text)];
} record_t;

static record_t s_records[96];
static atomic_size_t s_count;
static size_t s_seen; /* s_seen: records already checked */
static unsigned s_fillers;
static xiaotai_signal_t s_sync;
static cloud_sim s_loop;
static uint32_t s_ai, s_alarm;
static unsigned s_ai_revoked;

static void on_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!strcmp(event->name, FILLER)) {
        ++s_fillers;
        return;
    }
    /* The owner is the sole writer. Publish only fully initialized records. */
    const size_t index = atomic_load_explicit(&s_count, memory_order_relaxed);
    CHECK(index < sizeof s_records / sizeof s_records[0]);
    record_t *r = &s_records[index];
    snprintf(r->name, sizeof r->name, "%s", event->name);
    r->value = event->args.value;
    snprintf(r->text, sizeof r->text, "%s", event->args.text);
    atomic_store_explicit(&s_count, index + 1, memory_order_release);
}

static void ai_revoked(uint32_t id, xiaotai_revoke_t why, void *ctx)
{
    (void)why;
    (void)ctx;
    if (id == s_ai) {
        s_ai = 0;
        ++s_ai_revoked;
    }
}

static const xiaotai_activity_t AI = {.name = "ai", .resources = XIAOTAI_RESOURCE_AUDIO_IN, .revoked = ai_revoked};
static const xiaotai_activity_t ALARM = {.name = "alarm", .resources = XIAOTAI_RESOURCE_AUDIO_OUT};

static xiaotai_err_t recorder_init(void)
{
    static const char *const names[] = {XIAOTAI_EVENT_CALL_RINGING, XIAOTAI_EVENT_CALL_WAITING,
                                        XIAOTAI_EVENT_CALL_DIALING, XIAOTAI_EVENT_CALL_CONNECTED,
                                        XIAOTAI_EVENT_CALL_ENDED, FILLER};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        const xiaotai_err_t err = xiaotai_event_subscribe(names[i], on_event, NULL);
        if (err != XIAOTAI_OK) return err;
    }
    return XIAOTAI_OK;
}

static void framework_restart(void) {}
static const xiaotai_priority_t RANKS[] = {{"ai", 1}, {"alarm", 5}, {0}};
static const xiaotai_module_t RECORDER = {.name = "recorder", .init = recorder_init, .activities = RANKS};
static const xiaotai_module_t *s_modules[2];
static xiaotai_framework_config_t s_framework = {
    .modules = s_modules, .module_count = 2, .restart = framework_restart,
    .queue_depth = 8, .reserve_owner_terminal = true,
};

/* ------------------------------------------------------- owner-task jobs */

typedef void (*job_fn)(void);
static job_fn s_job;

static void job_runner(void *ctx)
{
    (void)ctx;
    if (s_job) s_job();
    xiaotai_signal_give(&s_sync);
}

/* Runs fn on the owner task, then lets the events it queued be dispatched. */
static void on_owner(job_fn fn)
{
    s_job = fn;
    CHECK(xiaotai_run(job_runner, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_sync, 3000));
    s_job = NULL;
    /* burst deliberately fills the queue. Retry only the unqueued fence,
     * never the job or an accepted fence. */
    xiaotai_err_t err = xiaotai_run(job_runner, NULL);
    for (int i = 0; err == XIAOTAI_ERR_NO_MEM && i < 300; ++i) {
        xiaotai_delay_ms(5);
        err = xiaotai_run(job_runner, NULL);
    }
    CHECK(err == XIAOTAI_OK && xiaotai_signal_take(&s_sync, 3000));
}

static xiaotai_call_status_t s_status;
static uint32_t s_session, s_old;
static xiaotai_err_t s_result;
static const char *s_current_name;

static void read_status(void)
{
    xiaotai_call_status(&s_status);
    (void)xiaotai_activity_current(&s_current_name);
}
static xiaotai_call_status_t status(void)
{
    on_owner(read_status);
    return s_status;
}
static const char *current_activity(void)
{
    on_owner(read_status);
    return s_current_name ? s_current_name : "";
}

static void do_announce(void) { s_result = xiaotai_call_announce("peer-a", &s_session); }
static void do_dial(void) { s_result = xiaotai_call_dial("peer-b", &s_session); }
static void do_accept(void) { s_result = xiaotai_call_accept(s_session); }
static void do_reject(void) { s_result = xiaotai_call_reject(s_session); }
static void do_hangup(void) { s_result = xiaotai_call_hangup(s_session); }
static void do_accept_old(void) { s_result = xiaotai_call_accept(s_old); }
static void do_hangup_old(void) { s_result = xiaotai_call_hangup(s_old); }
static void do_peer_cancel(void) { s_result = xiaotai_call_peer_cancel(0); }
static void ai_begin(void) { s_result = xiaotai_activity_begin(&AI, &s_ai); }
static void ai_end(void)
{
    if (s_ai) xiaotai_activity_end(s_ai);
    s_ai = 0;
}
static void alarm_begin(void) { s_result = xiaotai_activity_begin(&ALARM, &s_alarm); }
static void alarm_end(void) { xiaotai_activity_end(s_alarm); }
static void loop_peer_hangup(void) { s_result = sim_end(&s_loop, s_loop.live, XIAOTAI_CLOUD_SERVICE_RTC_END_REMOTE) ? XIAOTAI_OK : XIAOTAI_FAIL; }
static void loop_close(void) { s_result = sim_end(&s_loop, s_loop.closing, XIAOTAI_CLOUD_SERVICE_RTC_END_LOCAL) ? XIAOTAI_OK : XIAOTAI_FAIL; }
static void offline(void)
{
    const xiaotai_args_t args = {.value = 0};
    s_result = xiaotai_event_emit(XIAOTAI_EVENT_PRESENCE_CHANGED, &args, NULL, 0);
}

/* The next record is name with value (0: any) and text. */
static void expect(const char *name, uint32_t session, const char *text)
{
    CHECK(s_seen < s_count);
    const record_t *r = &s_records[s_seen++];
    if (strcmp(r->name, name) || (session && (uint32_t)r->value != session) || (text && strcmp(r->text, text))) {
        fprintf(stderr, "record %zu: %s %ld \"%s\", expected %s %lu \"%s\"\n", s_seen - 1, r->name, (long)r->value,
                r->text, name, (unsigned long)session, text ? text : "*");
        exit(1);
    }
}
static void expect_quiet(void) { CHECK(s_seen == s_count); }

static void wait_records(size_t count)
{
    for (int i = 0; i < 300 && s_count < count; ++i) {
        xiaotai_delay_ms(5);
        on_owner(NULL);
    }
    CHECK(s_count >= count);
}

/* ------------------------------------------------------------------ cases */

static void idle_incoming_accept(void)
{
    on_owner(do_announce);
    CHECK(s_result == XIAOTAI_OK && s_session);
    const uint32_t a = s_session;
    expect(XIAOTAI_EVENT_CALL_RINGING, a, "peer-a");
    CHECK(status().state == XIAOTAI_CALL_RINGING && !strcmp(current_activity(), "call"));

    on_owner(do_accept);
    CHECK(s_result == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_CONNECTED, a, "peer-a");
    CHECK(status().state == XIAOTAI_CALL_TALKING && s_loop.live);

    /* One session holds the audio: AI, a second call and a dial are refused. */
    on_owner(ai_begin);
    CHECK(s_result == XIAOTAI_ERR_BUSY && s_ai == 0);
    on_owner(do_announce);
    CHECK(s_result == XIAOTAI_ERR_BUSY && s_session == 0);
    on_owner(do_dial);
    CHECK(s_result == XIAOTAI_ERR_BUSY);
    CHECK(status().busy_refused == 2 && s_status.session == a);
    expect_quiet();

    s_session = a;
    on_owner(do_hangup);
    CHECK(s_result == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "local");
    CHECK(status().state == XIAOTAI_CALL_IDLE && s_status.last_end == XIAOTAI_CALL_END_LOCAL);
    CHECK(!strcmp(current_activity(), "") && !s_loop.live);
}

static void waiting_then_accept(void)
{
    on_owner(ai_begin);
    CHECK(s_result == XIAOTAI_OK && s_ai);
    const unsigned revoked = s_ai_revoked;
    on_owner(do_announce);
    const uint32_t a = s_session;
    CHECK(s_result == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_WAITING, a, "peer-a");
    /* The AI keeps the audio while the call waits as a notice. */
    CHECK(status().state == XIAOTAI_CALL_WAITING && !strcmp(current_activity(), "ai") && s_ai_revoked == revoked);

    on_owner(do_accept);
    CHECK(s_result == XIAOTAI_OK && s_ai_revoked == revoked + 1 && s_ai == 0);
    expect(XIAOTAI_EVENT_CALL_CONNECTED, a, "peer-a");
    CHECK(status().state == XIAOTAI_CALL_TALKING && !strcmp(current_activity(), "call"));
    on_owner(do_hangup);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "local");
}

static void waiting_then_reject(void)
{
    on_owner(ai_begin);
    CHECK(s_result == XIAOTAI_OK);
    const uint32_t ai = s_ai;
    const unsigned revoked = s_ai_revoked;
    on_owner(do_announce);
    const uint32_t a = s_session;
    expect(XIAOTAI_EVENT_CALL_WAITING, a, "peer-a");
    on_owner(do_reject);
    CHECK(s_result == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "rejected");
    /* The AI session is untouched: same activity, never revoked. */
    CHECK(status().state == XIAOTAI_CALL_IDLE && s_status.last_end == XIAOTAI_CALL_END_REJECTED);
    CHECK(!strcmp(current_activity(), "ai") && s_ai == ai && s_ai_revoked == revoked && s_loop.connects == 2);
    on_owner(ai_end);
}

static void missed_calls(void)
{
    on_owner(do_announce);
    const uint32_t a = s_session;
    expect(XIAOTAI_EVENT_CALL_RINGING, a, "peer-a");
    wait_records(s_seen + 1);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "missed");
    CHECK(!strcmp(current_activity(), ""));

    on_owner(ai_begin);
    on_owner(do_announce);
    const uint32_t b = s_session;
    expect(XIAOTAI_EVENT_CALL_WAITING, b, "peer-a");
    wait_records(s_seen + 1);
    expect(XIAOTAI_EVENT_CALL_ENDED, b, "missed");
    CHECK(!strcmp(current_activity(), "ai") && s_ai);
    on_owner(ai_end);
    CHECK(status().waiting_notices == 3);
}

static void stale_generations(void)
{
    on_owner(do_announce);
    const uint32_t a = s_session;
    expect(XIAOTAI_EVENT_CALL_RINGING, a, NULL);
    on_owner(do_reject);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "rejected");
    s_old = a;
    on_owner(do_accept_old);
    CHECK(s_result == XIAOTAI_ERR_INVALID_STATE);

    on_owner(do_announce);
    const uint32_t b = s_session;
    CHECK(b != a);
    expect(XIAOTAI_EVENT_CALL_RINGING, b, NULL);
    on_owner(do_hangup_old);
    CHECK(s_result == XIAOTAI_ERR_INVALID_STATE && status().state == XIAOTAI_CALL_RINGING && s_status.session == b);
    CHECK(s_status.stale_calls == 2);

    /* B talks, hangs up while the stack still closes its link; C rings. The
     * late close of B's link must not touch C. */
    on_owner(do_accept);
    expect(XIAOTAI_EVENT_CALL_CONNECTED, b, NULL);
    s_loop.closing = s_loop.live;
    on_owner(do_hangup);
    expect(XIAOTAI_EVENT_CALL_ENDED, b, "local");
    on_owner(do_announce);
    const uint32_t c = s_session;
    expect(XIAOTAI_EVENT_CALL_RINGING, c, NULL);
    on_owner(loop_close);
    CHECK(s_result == XIAOTAI_OK);
    CHECK(status().state == XIAOTAI_CALL_RINGING && s_status.session == c && s_status.stale_events == 1);
    expect_quiet();
    s_loop.closing = 0;
    on_owner(do_accept);
    expect(XIAOTAI_EVENT_CALL_CONNECTED, c, NULL);
    on_owner(do_hangup);
    expect(XIAOTAI_EVENT_CALL_ENDED, c, "local");
}

static void ends_from_elsewhere(void)
{
    /* The peer hangs up. */
    on_owner(do_announce);
    uint32_t a = s_session;
    on_owner(do_accept);
    expect(XIAOTAI_EVENT_CALL_RINGING, a, NULL);
    expect(XIAOTAI_EVENT_CALL_CONNECTED, a, NULL);
    on_owner(loop_peer_hangup);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "peer hangup");

    /* A higher-priority activity takes the audio. */
    on_owner(do_dial);
    a = s_session;
    expect(XIAOTAI_EVENT_CALL_DIALING, a, "peer-b");
    expect(XIAOTAI_EVENT_CALL_CONNECTED, a, "peer-b");
    on_owner(alarm_begin);
    CHECK(s_result == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "preempted");
    CHECK(!s_loop.live);
    on_owner(alarm_end);

    /* The peer refuses an outgoing call. */
    s_loop.refuse = XIAOTAI_CLOUD_SERVICE_RTC_END_REFUSED;
    on_owner(do_dial);
    a = s_session;
    expect(XIAOTAI_EVENT_CALL_DIALING, a, NULL);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "peer reject");
    s_loop.refuse = XIAOTAI_CLOUD_SERVICE_RTC_END_UNKNOWN;
    CHECK(!strcmp(current_activity(), ""));

    /* Offline ends a ringing call; a talking call goes on. */
    on_owner(do_announce);
    a = s_session;
    expect(XIAOTAI_EVENT_CALL_RINGING, a, NULL);
    on_owner(offline);
    CHECK(s_result == XIAOTAI_OK);
    on_owner(NULL);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "network");
    on_owner(do_announce);
    a = s_session;
    on_owner(do_accept);
    expect(XIAOTAI_EVENT_CALL_RINGING, a, NULL);
    expect(XIAOTAI_EVENT_CALL_CONNECTED, a, NULL);
    on_owner(offline);
    on_owner(NULL);
    CHECK(status().state == XIAOTAI_CALL_TALKING);
    on_owner(do_hangup);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "local");

    /* The caller gives up while the call waits. */
    on_owner(ai_begin);
    on_owner(do_announce);
    a = s_session;
    expect(XIAOTAI_EVENT_CALL_WAITING, a, NULL);
    on_owner(do_peer_cancel);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "peer cancel");
    CHECK(!strcmp(current_activity(), "ai"));
    on_owner(ai_end);
}

/* Fills the framework queue from the owner task, then runs two whole calls:
 * every notice and both ends must still arrive, in order. */
static uint32_t s_burst[2];
static void burst(void)
{
    const xiaotai_args_t args = {0};
    while (xiaotai_event_emit(FILLER, &args, NULL, 0) == XIAOTAI_OK) {
    }
    for (int i = 0; i < 2; ++i) {
        CHECK(xiaotai_call_announce("peer-a", &s_burst[i]) == XIAOTAI_OK);
        CHECK(xiaotai_call_reject(s_burst[i]) == XIAOTAI_OK);
    }
}

static void ends_survive_a_full_queue(void)
{
    const xiaotai_call_status_t before = status();
    on_owner(burst);
    wait_records(s_seen + 4);
    expect(XIAOTAI_EVENT_CALL_RINGING, s_burst[0], NULL);
    expect(XIAOTAI_EVENT_CALL_ENDED, s_burst[0], "rejected");
    expect(XIAOTAI_EVENT_CALL_RINGING, s_burst[1], NULL);
    expect(XIAOTAI_EVENT_CALL_ENDED, s_burst[1], "rejected");
    const xiaotai_call_status_t after = status();
    CHECK(after.notices_retried > before.notices_retried && after.notices_lost == 0);
    CHECK(after.ended == before.ended + 2 && s_fillers > 0);
}

/* ------------------------------------------------------------------ media */

#define MEDIA_FRAMES 50U
#define MEDIA_TOTAL (MEDIA_FRAMES * XIAOTAI_MEDIA_BOARD_FRAME)
static int16_t s_tone[MEDIA_TOTAL], s_heard[MEDIA_TOTAL + 4U * XIAOTAI_MEDIA_BOARD_FRAME];
static size_t s_heard_n;
static atomic_uint s_heard_calls;
static unsigned s_frame_index;

static void audio_out(void *ctx, const int16_t *pcm, size_t samples)
{
    (void)ctx;
    CHECK(s_heard_n + samples <= sizeof s_heard / sizeof s_heard[0]);
    memcpy(s_heard + s_heard_n, pcm, samples * sizeof *pcm);
    s_heard_n += samples;
    ++s_heard_calls;
}

static void defer_on(void) { s_loop.defer_frames = true; }
static void defer_off(void) { s_loop.defer_frames = false; }
static void send_frame(void)
{
    s_result = xiaotai_call_send_audio(s_tone + (size_t)s_frame_index * XIAOTAI_MEDIA_BOARD_FRAME,
                                       XIAOTAI_MEDIA_BOARD_FRAME);
}
static void send_short(void) { s_result = xiaotai_call_send_audio(s_tone, 100); }
/* Three frames queued in the loopback, then hang up before any poll. */
static void send_three_and_hang_up(void)
{
    for (unsigned i = 0; i < 3; ++i) CHECK(xiaotai_call_send_audio(s_tone, XIAOTAI_MEDIA_BOARD_FRAME) == XIAOTAI_OK);
    s_result = xiaotai_call_hangup(s_session);
}

static void media_end_to_end(void)
{
    /* 500 Hz at -12 dBFS: x[n] = 2 cos(w) x[n-1] - x[n-2]. */
    double a = 0.0, b = 8000.0 * 0.19509032201612825;
    for (size_t i = 0; i < MEDIA_TOTAL; ++i) {
        s_tone[i] = (int16_t)(a >= 0 ? a + 0.5 : a - 0.5);
        const double next = 2.0 * 0.98078528040323043 * b - a;
        a = b;
        b = next;
    }
    const xiaotai_call_status_t before = status();
    on_owner(send_frame);
    CHECK(s_result == XIAOTAI_ERR_INVALID_STATE); /* no call talks */
    on_owner(defer_on);
    on_owner(do_announce);
    const uint32_t m = s_session;
    on_owner(do_accept);
    CHECK(s_result == XIAOTAI_OK && status().state == XIAOTAI_CALL_TALKING);
    CHECK(s_status.media_opens == before.media_opens + 1 && s_status.media_closes == before.media_closes);
    on_owner(send_short);
    CHECK(s_result == XIAOTAI_ERR_INVALID_SIZE);

    /* Each frame waits in the loopback until the poll timer hands it over. */
    for (s_frame_index = 0; s_frame_index < MEDIA_FRAMES; ++s_frame_index) {
        on_owner(send_frame);
        CHECK(s_result == XIAOTAI_OK);
        for (int i = 0; i < 200 && s_heard_calls <= s_frame_index; ++i) {
            xiaotai_delay_ms(2);
            on_owner(NULL);
        }
        CHECK(s_heard_calls == s_frame_index + 1U);
    }
    on_owner(NULL); /* Finish the last poll before inspecting loopback state. */
    CHECK(s_heard_n == MEDIA_TOTAL && s_loop.polled >= MEDIA_FRAMES);
    /* The tone comes back through PCMA 8 kHz: best lag, signal to error. */
    double best = 0, signal = 0;
    unsigned best_lag = 0;
    const size_t from = 4U * XIAOTAI_MEDIA_BOARD_FRAME, n = MEDIA_TOTAL - from - 64U;
    for (size_t i = from; i < from + n; ++i) signal += (double)s_tone[i] * s_tone[i];
    for (unsigned lag = 0; lag < 64; ++lag) {
        double err = 0;
        for (size_t i = from; i < from + n; ++i) {
            const double d = (double)s_heard[i] - s_tone[i - lag];
            err += d * d;
        }
        if (signal / (err > 1 ? err : 1) > best) {
            best = signal / (err > 1 ? err : 1);
            best_lag = lag;
        }
    }
    printf("core_call: media 500 Hz over PCMA 8 kHz loopback: SNR %.0f (x), lag %u, %u frames each way\n", best,
           best_lag, MEDIA_FRAMES);
    CHECK(best > 316.0);
    xiaotai_call_status_t st = status();
    CHECK(st.frames_sent == before.frames_sent + MEDIA_FRAMES);
    CHECK(st.frames_received == before.frames_received + MEDIA_FRAMES);
    CHECK(st.frames_dropped == before.frames_dropped && st.polled >= before.polled + MEDIA_FRAMES);

    /* Hang up with three frames still queued: they go with the connection,
     * the bridge closes once, and nothing reaches audio_out afterwards. */
    const unsigned heard = s_heard_calls;
    const uint32_t dropped = s_loop.dropped;
    on_owner(send_three_and_hang_up);
    CHECK(s_result == XIAOTAI_OK);
    for (int i = 0; i < 10; ++i) {
        xiaotai_delay_ms(5);
        on_owner(NULL);
    }
    st = status();
    CHECK(s_heard_calls == heard && s_loop.dropped == dropped + 3U);
    CHECK(st.state == XIAOTAI_CALL_IDLE && st.media_closes == st.media_opens);
    CHECK(st.frames_sent == before.frames_sent + MEDIA_FRAMES + 3U);
    on_owner(send_frame);
    CHECK(s_result == XIAOTAI_ERR_INVALID_STATE);
    on_owner(defer_off);
    wait_records(s_seen + 3);
    expect(XIAOTAI_EVENT_CALL_RINGING, m, "peer-a");
    expect(XIAOTAI_EVENT_CALL_CONNECTED, m, "peer-a");
    expect(XIAOTAI_EVENT_CALL_ENDED, m, "local");
    expect_quiet();
}

/* ------------------------------------------------------------------ video */

static const uint8_t KEY_AU[] = {0, 0, 0, 1, 0x67, 0x42, 0, 0x1f, 0, 0, 0, 1, 0x68, 0xce, 0x38, 0x80,
                                 0, 0, 0, 1, 0x65, 0x88, 0x84, 0x21};
static const uint8_t DELTA_AU[] = {0, 0, 0, 1, 0x41, 0x9a, 0x02, 0x11};
static const uint8_t JPEG[] = {0xff, 0xd8, 0xff, 0xe0, 0, 0x10, 0xff, 0xd9};
static uint8_t s_seen_video[64];
static size_t s_seen_video_size;
static unsigned s_videos;
static xiaotai_call_video_t s_last_video;
static xiaotai_call_video_t s_video;

static void video_out(void *ctx, const xiaotai_call_video_t *frame)
{
    (void)ctx;
    ++s_videos;
    s_last_video = *frame;
    s_seen_video_size = frame->size < sizeof s_seen_video ? frame->size : sizeof s_seen_video;
    memcpy(s_seen_video, frame->data, s_seen_video_size);
}

static void send_video(void) { s_result = xiaotai_call_send_video(&s_video); }

/* The peer sends a broken MJPEG frame (no EOI): straight into the session, as
 * the loopback's peer would. */
static void peer_broken_jpeg(void)
{
    static const uint8_t cut[] = {0xff, 0xd8, 0xff, 0xe0, 0, 0x10};
    const xiaotai_call_video_t frame = {.key = true, .codec = XIAOTAI_VIDEO_MJPEG,
                                        .data = cut, .size = sizeof cut};
    s_loop.picture(&frame);
    s_result = XIAOTAI_OK;
}

static xiaotai_err_t video(xiaotai_video_mode_t codec, bool key, const uint8_t *data, size_t size)
{
    s_video = (xiaotai_call_video_t){.codec = codec, .key = key, .timestamp_ms = 40U * s_videos, .data = data,
                                     .size = size};
    on_owner(send_video);
    return s_result;
}

static void video_end_to_end(void)
{
    const xiaotai_call_status_t before = status();
    CHECK(video(XIAOTAI_VIDEO_H264, true, KEY_AU, sizeof KEY_AU) == XIAOTAI_ERR_INVALID_STATE); /* no call */
    on_owner(do_announce);
    const uint32_t v = s_session;
    on_owner(do_accept);
    CHECK(s_result == XIAOTAI_OK && status().state == XIAOTAI_CALL_TALKING);

    /* The call's video starts with a key frame. */
    CHECK(video(XIAOTAI_VIDEO_H264, false, DELTA_AU, sizeof DELTA_AU) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(video(XIAOTAI_VIDEO_H264, true, KEY_AU, sizeof KEY_AU) == XIAOTAI_OK);
    CHECK(s_videos == 1 && s_last_video.codec == XIAOTAI_VIDEO_H264 && s_last_video.key &&
          s_seen_video_size == sizeof KEY_AU && !memcmp(s_seen_video, KEY_AU, sizeof KEY_AU));
    CHECK(video(XIAOTAI_VIDEO_H264, false, DELTA_AU, sizeof DELTA_AU) == XIAOTAI_OK);
    CHECK(s_videos == 2 && !s_last_video.key && s_last_video.timestamp_ms == 40);
    CHECK(video(XIAOTAI_VIDEO_MJPEG, true, JPEG, sizeof JPEG) == XIAOTAI_OK);
    CHECK(s_videos == 3 && s_last_video.codec == XIAOTAI_VIDEO_MJPEG && !memcmp(s_seen_video, JPEG, sizeof JPEG));

    /* Broken MJPEG frames are refused, not carried: cut at either end, or
     * another codec's bytes; one arriving from the peer never reaches video_out. */
    CHECK(video(XIAOTAI_VIDEO_MJPEG, true, JPEG + 2, sizeof JPEG - 2) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(video(XIAOTAI_VIDEO_MJPEG, true, JPEG, sizeof JPEG - 2) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(video(XIAOTAI_VIDEO_MJPEG, true, KEY_AU, sizeof KEY_AU) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(video(XIAOTAI_VIDEO_MJPEG, true, JPEG, 3) == XIAOTAI_ERR_INVALID_ARG);
    on_owner(peer_broken_jpeg);
    CHECK(s_videos == 3);
    /* Refused without sending: no codec, empty, too big. */
    CHECK(video(XIAOTAI_VIDEO_H265, true, KEY_AU, sizeof KEY_AU) == XIAOTAI_ERR_NOT_SUPPORTED);
    CHECK(video(XIAOTAI_VIDEO_OFF, true, KEY_AU, sizeof KEY_AU) == XIAOTAI_ERR_NOT_SUPPORTED);
    CHECK(video((xiaotai_video_mode_t)9, true, KEY_AU, sizeof KEY_AU) == XIAOTAI_ERR_NOT_SUPPORTED);
    CHECK(video(XIAOTAI_VIDEO_H264, true, KEY_AU, 0) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(video(XIAOTAI_VIDEO_H264, true, KEY_AU, XIAOTAI_CALL_VIDEO_MAX + 1U) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(s_videos == 3);

    /* A frame the stack cannot take breaks the chain: deltas wait for the
     * next key frame (the deferring loopback holds at most 320 bytes). */
    static uint8_t big[1024];
    memcpy(big, KEY_AU, sizeof KEY_AU);
    on_owner(defer_on);
    CHECK(video(XIAOTAI_VIDEO_H264, true, big, sizeof big) == XIAOTAI_ERR_INVALID_SIZE);
    on_owner(defer_off);
    CHECK(video(XIAOTAI_VIDEO_H264, false, DELTA_AU, sizeof DELTA_AU) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(video(XIAOTAI_VIDEO_H264, true, KEY_AU, sizeof KEY_AU) == XIAOTAI_OK && s_videos == 4);

    on_owner(do_hangup);
    CHECK(video(XIAOTAI_VIDEO_H264, true, KEY_AU, sizeof KEY_AU) == XIAOTAI_ERR_INVALID_STATE);
    const xiaotai_call_status_t st = status();
    CHECK(st.video_sent == before.video_sent + 4U && st.video_keys_sent == before.video_keys_sent + 3U);
    CHECK(st.video_received == before.video_received + 4U && st.video_keys_received == before.video_keys_received + 3U);
    CHECK(st.video_dropped == before.video_dropped + 1U && st.video_waiting_key == before.video_waiting_key + 2U);
    CHECK(st.video_bytes_sent == before.video_bytes_sent + 2U * sizeof KEY_AU + sizeof DELTA_AU + sizeof JPEG);
    CHECK(st.video_bytes_received == st.video_bytes_sent - before.video_bytes_sent + before.video_bytes_received);
    CHECK(st.frames_sent == before.frames_sent && st.frames_dropped == before.frames_dropped);
    CHECK(st.video_rejected == before.video_rejected + 5U); /* 4 out, 1 in */
    wait_records(s_seen + 3);
    expect(XIAOTAI_EVENT_CALL_RINGING, v, "peer-a");
    expect(XIAOTAI_EVENT_CALL_CONNECTED, v, "peer-a");
    expect(XIAOTAI_EVENT_CALL_ENDED, v, "local");
    expect_quiet();
    printf("core_call: video over the loopback: %u frames back (H.264 key, delta, MJPEG, key), 2 waited for a key, "
           "5 broken MJPEG refused (4 out, 1 in)\n",
           s_videos);
}

/* Key frames on request: ours, which the loopback peer (this device) turns
 * straight back into it asking us, and the peer's own. Each makes the board's
 * encoder hook fire and holds deltas until the key frame it asks for. */
static unsigned s_key_asks;
static void video_key(void *ctx)
{
    (void)ctx;
    ++s_key_asks;
}
static void do_request_key(void) { s_result = xiaotai_call_request_key(); }
static void loop_peer_key(void)
{
    s_result = sim_key(&s_loop) ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static void video_key_requests(void)
{
    const xiaotai_call_status_t before = status();
    on_owner(do_request_key);
    CHECK(s_result == XIAOTAI_ERR_INVALID_STATE && s_key_asks == 0); /* no call */
    on_owner(loop_peer_key);
    CHECK(s_result == XIAOTAI_FAIL && s_key_asks == 0);
    on_owner(do_announce);
    const uint32_t k = s_session;
    on_owner(do_accept);
    CHECK(s_result == XIAOTAI_OK && status().state == XIAOTAI_CALL_TALKING);
    CHECK(video(XIAOTAI_VIDEO_H264, true, KEY_AU, sizeof KEY_AU) == XIAOTAI_OK);
    CHECK(video(XIAOTAI_VIDEO_H264, false, DELTA_AU, sizeof DELTA_AU) == XIAOTAI_OK);

    on_owner(do_request_key);
    CHECK(s_result == XIAOTAI_OK && s_key_asks == 1 && s_loop.key_requests == 1);
    CHECK(video(XIAOTAI_VIDEO_H264, false, DELTA_AU, sizeof DELTA_AU) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(video(XIAOTAI_VIDEO_H264, true, KEY_AU, sizeof KEY_AU) == XIAOTAI_OK && s_last_video.key);
    CHECK(video(XIAOTAI_VIDEO_H264, false, DELTA_AU, sizeof DELTA_AU) == XIAOTAI_OK);

    on_owner(loop_peer_key);
    CHECK(s_result == XIAOTAI_OK && s_key_asks == 2);
    CHECK(video(XIAOTAI_VIDEO_H264, false, DELTA_AU, sizeof DELTA_AU) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(video(XIAOTAI_VIDEO_H264, true, KEY_AU, sizeof KEY_AU) == XIAOTAI_OK);

    on_owner(do_hangup);
    on_owner(do_request_key);
    CHECK(s_result == XIAOTAI_ERR_INVALID_STATE && s_key_asks == 2 && s_loop.key_requests == 1);
    const xiaotai_call_status_t st = status();
    CHECK(st.video_key_requests == before.video_key_requests + 2U);
    CHECK(st.video_key_requests_sent == before.video_key_requests_sent + 1U);
    CHECK(st.video_waiting_key == before.video_waiting_key + 2U);
    CHECK(st.video_keys_sent == before.video_keys_sent + 3U && st.video_sent == before.video_sent + 5U);
    wait_records(s_seen + 3);
    expect(XIAOTAI_EVENT_CALL_RINGING, k, "peer-a");
    expect(XIAOTAI_EVENT_CALL_CONNECTED, k, "peer-a");
    expect(XIAOTAI_EVENT_CALL_ENDED, k, "local");
    expect_quiet();
    printf("core_call: key frames on request: 2 asked of us (1 ours reflected, 1 the peer's), deltas held until each key\n");
}

static atomic_uint ring_delay;
xiaotai_err_t __real_xiaotai_timer_start(uint32_t, xiaotai_timer_fn_t, void *, uint32_t *);
xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t delay, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    atomic_store(&ring_delay, delay);
    return __real_xiaotai_timer_start(delay, fn, ctx, id);
}

static void without_simulator(void)
{
    CHECK(xiaotai_call_configure(NULL) == XIAOTAI_OK);
    CHECK(xiaotai_framework_start(&s_framework) == XIAOTAI_OK);
    atomic_store(&ring_delay, 0);
    on_owner(do_announce);
#if defined(XIAOTAI_PRODUCT_RING_TIMEOUT_S) && XIAOTAI_PRODUCT_RING_TIMEOUT_S > 0
    CHECK(atomic_load(&ring_delay) == XIAOTAI_PRODUCT_RING_TIMEOUT_S * 1000U);
#else
    CHECK(atomic_load(&ring_delay) == 45000U);
#endif
    const uint32_t a = s_session;
    on_owner(do_accept);
    expect(XIAOTAI_EVENT_CALL_RINGING, a, NULL);
    expect(XIAOTAI_EVENT_CALL_ENDED, a, "failed");
    CHECK(!strcmp(current_activity(), ""));
    xiaotai_framework_reset();
}

static void configuration(void)
{
    const xiaotai_call_cloud_config_t unsupported = {
        .session = (void *)&s_loop, .video_mode = XIAOTAI_VIDEO_H265};
    CHECK(xiaotai_call_configure_cloud(&unsupported) == XIAOTAI_ERR_NOT_SUPPORTED);
    CHECK(xiaotai_call_configure_cloud(NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_call_configure_cloud(&(xiaotai_call_cloud_config_t){0}) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(!strcmp(xiaotai_call_end_name(XIAOTAI_CALL_END_SYSTEM), "system"));
    CHECK(!strcmp(xiaotai_call_end_name((xiaotai_call_end_t)99), "?"));
    CHECK(!strcmp(xiaotai_call_state_name(XIAOTAI_CALL_WAITING), "waiting"));
    CHECK(!strcmp(XIAOTAI_CALL_PRESENCE_EVENT, XIAOTAI_EVENT_PRESENCE_CHANGED));
}

int main(void)
{
    CHECK(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);
    configuration();
    s_modules[0] = xiaotai_call_module();
    s_modules[1] = &RECORDER;

    /* Not running yet. */
    uint32_t session = 7;
    CHECK(xiaotai_call_announce("p", &session) == XIAOTAI_ERR_INVALID_STATE && session == 0);
    CHECK(xiaotai_call_announce("", &session) == XIAOTAI_ERR_INVALID_ARG);

    const xiaotai_call_config_t config = {
        .ring_timeout_ms = RING_MS,
        .audio_out = audio_out, .video_out = video_out, .video_key = video_key};
    CHECK(xiaotai_call_configure(&config) == XIAOTAI_OK);
    call_use_sim(&s_loop);
    CHECK(xiaotai_framework_start(&s_framework) == XIAOTAI_OK);
    CHECK(xiaotai_call_configure(&config) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(s_loop.picture != NULL);
    CHECK(xiaotai_call_announce_ref("peer", NULL, &session) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_call_dial_ref("peer", NULL, &session) == XIAOTAI_ERR_INVALID_STATE);

    idle_incoming_accept();
    waiting_then_accept();
    waiting_then_reject();
    missed_calls();
    stale_generations();
    ends_from_elsewhere();
    ends_survive_a_full_queue();
    media_end_to_end();
    video_end_to_end();
    video_key_requests();
    const xiaotai_call_status_t final = status();
    CHECK(final.media_opens == final.connected && final.media_closes == final.media_opens);
    CHECK(final.notices_lost == 0 && final.ended == final.announced + final.dialled);
    xiaotai_framework_reset();
    without_simulator();
    printf("core_call: %lu calls, %lu waiting notices, %lu retried notices, 0 lost\n",
           (unsigned long)(final.announced + final.dialled), (unsigned long)final.waiting_notices,
           (unsigned long)final.notices_retried);
    return 0;
}
