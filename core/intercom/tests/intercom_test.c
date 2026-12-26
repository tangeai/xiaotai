// SPDX-License-Identifier: MIT
/* Intercom room on the real framework with the call module (loopback RTC
 * backend) and the AI chat: join and leave, members, push to talk and the
 * floor (another member talking refuses the press, collisions are counted),
 * the single audio lease (the AI cannot start in a room, a room cannot start
 * during an AI chat), the incoming call (Q4): while in the room it becomes a
 * notice, rejecting it keeps the room, accepting it suspends the room and
 * gives up the floor, and the room listens again once the call ended, showing
 * who talks by then. Every room ends with exactly one end event; no event is
 * lost. The room's media over its own loopback link: push to talk sends PCMA
 * frames that come back decoded, release stops them, a call that takes the
 * audio closes the room's bridge (the call talks), the resume opens it, and
 * leaving hangs the link up; nothing is dropped. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/ai_chat.h"
#include "xiaotai/call.h"
#include "xiaotai/framework.h"
#include "xiaotai/intercom.h"
#include "xiaotai/media.h"
#include "xiaotai/port/os.h"
#include "../../call/src/cloud_sim.h"
#include "../../call/tests/cloud_stub.h"

/* Compile only. Neither cloud entry point needs to be linked here. */
typedef struct xiaotai_cloud_service_access_ref access_ref;
typedef struct xiaotai_cloud_service_session *cloud_session;
_Static_assert(_Generic(((xiaotai_call_cloud_config_t *)0)->session, cloud_session: 1, default: 0) &&
               _Generic(((xiaotai_intercom_cloud_config_t *)0)->session, cloud_session: 1, default: 0),
               "both modules borrow the cloud session");
_Static_assert(_Generic(((xiaotai_call_cloud_config_t *)0)->video_mode, xiaotai_video_mode_t: 1, default: 0),
               "call video uses the media control mode");
typedef xiaotai_err_t (*call_ref_fn)(const char *, const access_ref *, uint32_t *);
typedef xiaotai_err_t (*join_ref_fn)(const char *, const access_ref *);
_Static_assert(_Generic(&xiaotai_call_announce_ref, call_ref_fn: 1, default: 0) &&
               _Generic(&xiaotai_call_dial_ref, call_ref_fn: 1, default: 0) &&
               _Generic(&xiaotai_intercom_join_ref, join_ref_fn: 1, default: 0),
               "cloud entries accept opaque references");

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

typedef struct {
    char name[24];
    int32_t value;
    char text[XIAOTAI_ARG_TEXT_MAX];
} record_t;

static record_t s_records[128];
static size_t s_count, s_seen;
static xiaotai_signal_t s_sync;
static cloud_sim s_loop, s_room_loop;
static unsigned s_room_heard;
static size_t s_room_samples;
static int16_t s_mic[XIAOTAI_MEDIA_BOARD_FRAME];

static void room_audio(void *ctx, const int16_t *pcm, size_t samples)
{
    (void)ctx;
    (void)pcm;
    ++s_room_heard;
    s_room_samples += samples;
}

static void on_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (s_count >= sizeof s_records / sizeof s_records[0]) return;
    record_t *r = &s_records[s_count++];
    snprintf(r->name, sizeof r->name, "%s", event->name);
    r->value = event->args.value;
    snprintf(r->text, sizeof r->text, "%s", event->args.text);
}

static xiaotai_err_t recorder_init(void)
{
    static const char *const names[] = {XIAOTAI_INTERCOM_EVENT_STATE, XIAOTAI_INTERCOM_EVENT_ENDED,
                                        XIAOTAI_EVENT_CALL_RINGING, XIAOTAI_EVENT_CALL_WAITING,
                                        XIAOTAI_EVENT_CALL_ENDED};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        const xiaotai_err_t err = xiaotai_event_subscribe(names[i], on_event, NULL);
        if (err != XIAOTAI_OK) return err;
    }
    return XIAOTAI_OK;
}

static void framework_restart(void) {}
static const xiaotai_module_t RECORDER = {.name = "recorder", .init = recorder_init};
static const xiaotai_module_t *s_modules[4];
static xiaotai_framework_config_t s_framework = {
    .modules = s_modules, .module_count = 4, .restart = framework_restart, .reserve_owner_terminal = true};

/* ------------------------------------------------------- owner-task jobs */

typedef void (*job_fn)(void);
static job_fn s_job;

static void job_runner(void *ctx)
{
    (void)ctx;
    if (s_job) s_job();
    xiaotai_signal_give(&s_sync);
}

/* Runs fn on the owner task, then lets the events it queued (and those their
 * handlers queued) be dispatched. */
static void on_owner(job_fn fn)
{
    s_job = fn;
    CHECK(xiaotai_run(job_runner, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_sync, 3000));
    s_job = NULL;
    for (int i = 0; i < 3; ++i)
        CHECK(xiaotai_run(job_runner, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_sync, 3000));
}

static xiaotai_err_t s_result;
static uint32_t s_session;
static xiaotai_intercom_status_t s_room;
static xiaotai_call_status_t s_call;
static const char *s_current_name;
static const char *s_arg;
static bool s_flag;

static void read_status(void)
{
    xiaotai_intercom_status(&s_room);
    xiaotai_call_status(&s_call);
    s_current_name = NULL;
    (void)xiaotai_activity_current(&s_current_name);
}
static void do_join(void) { s_result = xiaotai_intercom_join(s_arg); }
static void do_leave(void) { s_result = xiaotai_intercom_leave(); }
static void do_closed(void) { s_result = xiaotai_intercom_closed(); }
static void do_press(void) { s_result = xiaotai_intercom_press(); }
static void do_release(void) { s_result = xiaotai_intercom_release(); }
static void do_member(void) { s_result = xiaotai_intercom_member(s_arg, s_flag); }
static void do_talk(void) { s_result = xiaotai_intercom_remote_talk(s_arg, s_flag); }
static void do_ai(void) { s_result = xiaotai_ai_chat_listen(); }
static void do_ai_stop(void) { xiaotai_ai_chat_stop(); }
static void do_announce(void) { s_result = xiaotai_call_announce("caller", NULL, &s_session); }
static void do_accept(void) { s_result = xiaotai_call_accept(s_session); }
static void do_reject(void) { s_result = xiaotai_call_reject(s_session); }
static void do_hangup(void) { s_result = xiaotai_call_hangup(s_session); }
static void do_send(void) { s_result = xiaotai_intercom_send_audio(s_mic, XIAOTAI_MEDIA_BOARD_FRAME); }
static void do_send_short(void) { s_result = xiaotai_intercom_send_audio(s_mic, 10); }
static void do_send_call(void) { s_result = xiaotai_call_send_audio(s_mic, XIAOTAI_MEDIA_BOARD_FRAME); }

static xiaotai_err_t run(job_fn fn)
{
    s_result = XIAOTAI_FAIL;
    on_owner(fn);
    return s_result;
}
static xiaotai_err_t run_arg(job_fn fn, const char *arg, bool flag)
{
    s_arg = arg;
    s_flag = flag;
    return run(fn);
}

static const xiaotai_intercom_status_t *room(void)
{
    on_owner(read_status);
    return &s_room;
}

static int32_t packed(xiaotai_intercom_state_t state, unsigned members, bool by_call)
{
    return (int32_t)state | (int32_t)members << 8 | (by_call ? 1 << 16 : 0);
}

/* The next record is name with value (when value >= 0) and text (when not NULL). */
static void expect(const char *name, int32_t value, const char *text)
{
    CHECK(s_seen < s_count);
    const record_t *r = &s_records[s_seen++];
    if (strcmp(r->name, name) || (value >= 0 && r->value != value) || (text && strcmp(r->text, text))) {
        fprintf(stderr, "record %zu: %s 0x%x \"%s\", expected %s 0x%x \"%s\"\n", s_seen - 1, r->name,
                (unsigned)r->value, r->text, name, (unsigned)value, text ? text : "*");
        exit(1);
    }
}
static void expect_quiet(void)
{
    if (s_seen != s_count) {
        fprintf(stderr, "unexpected record %s 0x%x \"%s\"\n", s_records[s_seen].name, (unsigned)s_records[s_seen].value,
                s_records[s_seen].text);
        exit(1);
    }
}

static void join_members_floor(void)
{
    CHECK(room()->state == XIAOTAI_INTERCOM_IDLE && !s_room.holds_audio);
    CHECK(run(do_press) == XIAOTAI_ERR_INVALID_STATE && run(do_leave) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(run_arg(do_member, "bob", true) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(run_arg(do_join, "", false) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(run_arg(do_join, "a-room-name-that-is-far-too-long-for-it", false) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(run_arg(do_join, "bad\nname", false) == XIAOTAI_ERR_INVALID_ARG);
    expect_quiet();

    CHECK(run_arg(do_join, "family", false) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 0, false), "");
    CHECK(room()->holds_audio && !strcmp(s_room.room, "family") && s_room.joins == 1);
    CHECK(s_current_name && !strcmp(s_current_name, "room"));
    CHECK(run_arg(do_join, "other", false) == XIAOTAI_ERR_INVALID_STATE);
    /* One audio lease: the AI cannot start while the room holds it. */
    CHECK(run(do_ai) == XIAOTAI_ERR_BUSY);

    CHECK(run_arg(do_member, "bob", true) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 1, false), "");
    CHECK(run_arg(do_member, "bob", true) == XIAOTAI_OK); /* twice: nothing */
    CHECK(run_arg(do_member, "carol", true) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 2, false), "");
    CHECK(run_arg(do_member, "nobody", false) == XIAOTAI_OK);
    CHECK(run_arg(do_member, "", true) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(run_arg(do_talk, "stranger", true) == XIAOTAI_ERR_NOT_FOUND);
    expect_quiet();

    /* Push to talk; a member who starts meanwhile collides. */
    CHECK(run(do_press) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_TALKING, 2, false), "");
    CHECK(run(do_press) == XIAOTAI_OK);
    CHECK(run_arg(do_talk, "bob", true) == XIAOTAI_OK && room()->collisions == 1 && s_room.talker[0] == '\0');
    CHECK(run(do_release) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 2, false), "");
    CHECK(run(do_release) == XIAOTAI_ERR_INVALID_STATE);
    expect_quiet();

    /* Another member talks: pressing is refused, a third one collides. */
    CHECK(run_arg(do_talk, "bob", true) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_RECEIVING, 2, false), "bob");
    CHECK(run(do_press) == XIAOTAI_ERR_BUSY && room()->floor_denied == 1 && s_room.state == XIAOTAI_INTERCOM_RECEIVING);
    CHECK(run_arg(do_talk, "carol", true) == XIAOTAI_OK && room()->collisions == 2 && !strcmp(s_room.talker, "bob"));
    CHECK(run_arg(do_talk, "carol", false) == XIAOTAI_OK && room()->state == XIAOTAI_INTERCOM_RECEIVING);
    CHECK(run_arg(do_talk, "bob", false) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 2, false), "");
    /* A member who leaves while talking frees the floor. */
    CHECK(run_arg(do_talk, "carol", true) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_RECEIVING, 2, false), "carol");
    CHECK(run_arg(do_member, "carol", false) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 1, false), "");
    CHECK(room()->members == 1 && !strcmp(s_room.member[0], "bob") && s_room.talks == 1);
    expect_quiet();

    /* Up to XIAOTAI_INTERCOM_MEMBERS others. */
    static const char *const more[] = {"m2", "m3", "m4", "m5", "m6", "m7", "m8"};
    for (size_t i = 0; i < 7; ++i) {
        CHECK(run_arg(do_member, more[i], true) == XIAOTAI_OK);
        expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, (unsigned)i + 2U, false), "");
    }
    CHECK(run_arg(do_member, "m9", true) == XIAOTAI_ERR_NO_MEM && room()->members_refused == 1);
    for (size_t i = 0; i < 7; ++i) {
        CHECK(run_arg(do_member, more[i], false) == XIAOTAI_OK);
        expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 7U - (unsigned)i, false), "");
    }
    expect_quiet();
}

static void incoming_call(void)
{
    /* A call while in the room: a notice; rejecting it keeps the room. */
    CHECK(run(do_announce) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_WAITING, -1, "caller");
    CHECK(room()->state == XIAOTAI_INTERCOM_LISTENING && s_room.holds_audio && s_call.state == XIAOTAI_CALL_WAITING);
    CHECK(!strcmp(s_current_name, "room"));
    CHECK(run(do_press) == XIAOTAI_OK); /* the room goes on while the notice waits */
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_TALKING, 1, false), "");
    CHECK(run(do_reject) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_ENDED, -1, "rejected");
    CHECK(room()->state == XIAOTAI_INTERCOM_TALKING && s_room.holds_audio && s_room.preempted == 0);
    CHECK(run(do_release) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 1, false), "");
    expect_quiet();

    /* Accepting it suspends the room and gives up the floor. */
    CHECK(run(do_press) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_TALKING, 1, false), "");
    CHECK(run(do_announce) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_WAITING, -1, "caller");
    CHECK(run(do_accept) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_SUSPENDED, 1, true), "");
    CHECK(room()->state == XIAOTAI_INTERCOM_SUSPENDED && !s_room.holds_audio && s_room.suspended_by_call);
    CHECK(s_room.preempted == 1 && !strcmp(s_current_name, "call"));
    CHECK(run(do_press) == XIAOTAI_ERR_INVALID_STATE && run(do_release) == XIAOTAI_ERR_INVALID_STATE);
    /* The room goes on without us: bob starts talking, noted for later. */
    CHECK(run_arg(do_talk, "bob", true) == XIAOTAI_OK && !strcmp(room()->talker, "bob"));
    CHECK(s_room.state == XIAOTAI_INTERCOM_SUSPENDED);
    expect_quiet();

    /* The call ends: the room takes the audio back and hears bob. */
    CHECK(run(do_hangup) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_ENDED, -1, "local");
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_RECEIVING, 1, false), "bob");
    CHECK(room()->holds_audio && s_room.resumed == 1 && !s_room.suspended_by_call && !strcmp(s_current_name, "room"));
    CHECK(run_arg(do_talk, "bob", false) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 1, false), "");
    expect_quiet();
}

static void endings(void)
{
    CHECK(run(do_leave) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_IDLE, 0, false), "");
    expect(XIAOTAI_INTERCOM_EVENT_ENDED, XIAOTAI_INTERCOM_END_LEFT, "left");
    CHECK(room()->state == XIAOTAI_INTERCOM_IDLE && !s_room.holds_audio && s_room.room[0] == '\0' && s_room.ended == 1);
    CHECK(s_room.members == 0 && s_current_name == NULL);
    CHECK(run(do_leave) == XIAOTAI_ERR_INVALID_STATE && run(do_closed) == XIAOTAI_ERR_INVALID_STATE);

    /* An AI chat holds the audio: no room. */
    CHECK(run(do_ai) == XIAOTAI_OK);
    CHECK(run_arg(do_join, "family", false) == XIAOTAI_ERR_BUSY && room()->busy_refused == 1);
    CHECK(s_room.state == XIAOTAI_INTERCOM_IDLE);
    on_owner(do_ai_stop);
    expect_quiet();

    /* The service closes a room. */
    CHECK(run_arg(do_join, "kitchen", false) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 0, false), "");
    CHECK(run(do_closed) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_IDLE, 0, false), "");
    expect(XIAOTAI_INTERCOM_EVENT_ENDED, XIAOTAI_INTERCOM_END_CLOSED, "closed");
    CHECK(room()->ended == 2 && s_room.joins == 2 && s_room.notices_lost == 0);
    expect_quiet();

    CHECK(!strcmp(xiaotai_intercom_state_name(XIAOTAI_INTERCOM_SUSPENDED), "suspended"));
    CHECK(!strcmp(xiaotai_intercom_state_name((xiaotai_intercom_state_t)99), "unknown"));
    CHECK(!strcmp(xiaotai_intercom_end_name(XIAOTAI_INTERCOM_END_SYSTEM), "system"));
}

static void room_media(void)
{
    for (size_t i = 0; i < XIAOTAI_MEDIA_BOARD_FRAME; ++i) s_mic[i] = (int16_t)((int)(i % 40U) * 400 - 8000);
    const xiaotai_intercom_status_t before = *room();
    const unsigned heard = s_room_heard;
    CHECK(run_arg(do_join, "lab", false) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 0, false), "");
    CHECK(room()->linked && s_room.links == before.links + 1 && s_room_loop.live);
    CHECK(s_room.media_opens == before.media_opens + 1);
    CHECK(run(do_send) == XIAOTAI_ERR_INVALID_STATE); /* listening: the microphone is not ours */

    /* Push to talk: 50 frames out, each back decoded. */
    CHECK(run(do_press) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_TALKING, 0, false), "");
    CHECK(run(do_send_short) == XIAOTAI_ERR_INVALID_SIZE);
    for (int i = 0; i < 50; ++i) CHECK(run(do_send) == XIAOTAI_OK);
    CHECK(s_room_heard == heard + 50U && s_room_samples >= 50U * XIAOTAI_MEDIA_BOARD_FRAME);
    CHECK(run(do_release) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 0, false), "");
    CHECK(run(do_send) == XIAOTAI_ERR_INVALID_STATE); /* released: the microphone stops */

    /* A call takes the audio while we talk: the room's bridge closes, the
     * call talks, the room's frames are refused. */
    CHECK(run(do_press) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_TALKING, 0, false), "");
    CHECK(run(do_announce) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_WAITING, -1, "caller");
    CHECK(run(do_accept) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_SUSPENDED, 0, true), "");
    CHECK(run(do_send) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(run(do_send_call) == XIAOTAI_OK);
    CHECK(room()->linked && s_room.media_closes == before.media_closes + 1 && s_call.frames_sent >= 1);

    /* The call ends: the room's bridge opens again, talking works again. */
    CHECK(run(do_hangup) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_ENDED, -1, "local");
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 0, false), "");
    CHECK(room()->media_opens == before.media_opens + 2);
    CHECK(run(do_press) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_TALKING, 0, false), "");
    for (int i = 0; i < 3; ++i) CHECK(run(do_send) == XIAOTAI_OK);
    CHECK(run(do_release) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_LISTENING, 0, false), "");

    /* Leaving hangs the link up. */
    CHECK(run(do_leave) == XIAOTAI_OK);
    expect(XIAOTAI_INTERCOM_EVENT_STATE, packed(XIAOTAI_INTERCOM_IDLE, 0, false), "");
    expect(XIAOTAI_INTERCOM_EVENT_ENDED, XIAOTAI_INTERCOM_END_LEFT, "left");
    expect_quiet();
    const xiaotai_intercom_status_t *after = room();
    CHECK(!after->linked && !s_room_loop.live && after->media_opens == after->media_closes);
    CHECK(after->frames_sent == before.frames_sent + 53U && after->frames_received == before.frames_received + 53U);
    CHECK(after->frames_dropped == 0 && after->link_failures == 0 && s_room_heard == heard + 53U);
    printf("core_intercom: room media over the loopback: 53 PCMA frames out and back, 0 dropped, "
           "bridge %u opens %u closes\n", (unsigned)after->media_opens, (unsigned)after->media_closes);
}

static void do_join_ref(void)
{
    xiaotai_cloud_service_access_ref ref = {{42, 17}};
    s_result = xiaotai_intercom_join_ref("family", &ref);
}

static void do_dial_ref(void)
{
    xiaotai_cloud_service_access_ref ref = {{42, 17}};
    s_result = xiaotai_call_dial_ref("peer", &ref, &s_session);
}

static void do_listen(void)
{
    s_result = xiaotai_call_dial_ref("peer", NULL, &s_session);
}

static void wait_count(atomic_uint *counter, unsigned value)
{
    for (unsigned i = 0; i < 500 && *counter < value; ++i) xiaotai_delay_ms(2);
    CHECK(*counter == value);
}

static void state(uint64_t gen, xiaotai_cloud_service_rtc_state phase)
{
    const xiaotai_cloud_service_rtc_event ev = {.generation = gen, .state = phase};
    CHECK(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, NULL, &ev, sizeof ev));
}

static void detail(uint64_t gen, xiaotai_cloud_service_rtc_end_reason reason)
{
    const xiaotai_cloud_service_rtc_ended_event d = {
        .event = {.generation = gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_ENDED}, .reason = reason};
    CHECK(!xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL, NULL, &d, sizeof d));
}

static void cloud_replay(void)
{
    const xiaotai_call_cloud_config_t call = {.session = fixture_session};
    const xiaotai_intercom_cloud_config_t room_cfg = {.session = fixture_session};
    CHECK(!xiaotai_call_configure_cloud(&call));
    CHECK(!xiaotai_intercom_configure_cloud(&room_cfg));
    CHECK(xiaotai_call_configure(NULL) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_intercom_configure(NULL) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(!xiaotai_framework_start(&s_framework));
    CHECK(xiaotai_call_configure_cloud(&call) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_intercom_configure_cloud(&room_cfg) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_intercom_join_ref("family", NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(business_generation(UINT32_MAX) == UINT32_MAX);
    CHECK(!run(do_join_ref));
    wait_count(&starts, 1);
    const uint64_t first = generation;
    CHECK(first == (uint64_t)UINT32_MAX + 1U);
    state(first + 1, XIAOTAI_CLOUD_SERVICE_RTC_READY);
    on_owner(read_status);
    xiaotai_delay_ms(30);
    CHECK(!connects && !joins);
    state(first, XIAOTAI_CLOUD_SERVICE_RTC_READY);
    state(first, XIAOTAI_CLOUD_SERVICE_RTC_READY);
    wait_count(&connects, 1);
    CHECK(!joins);
    state(first, XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED);
    state(first, XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED);
    wait_count(&joins, 1);
    for (int i = 0; i < 100 && !room()->linked; ++i) xiaotai_delay_ms(2);
    CHECK(room()->linked && room()->links == 1);
    CHECK(!run(do_press));
    wait_count(&mics, 1);
    CHECK(!run(do_release));
    wait_count(&mics, 2);
    CHECK(!run(do_leave));
    CHECK(!run(do_dial_ref));
    wait_count(&starts, 2);
    CHECK(drains == 3 && leaves == 1 && joins == 1 && connects == 1);
    const uint64_t second = generation;
    state(first, XIAOTAI_CLOUD_SERVICE_RTC_ENDED);
    state(second, XIAOTAI_CLOUD_SERVICE_RTC_READY);
    wait_count(&connects, 2);
    detail(second, XIAOTAI_CLOUD_SERVICE_RTC_END_REFUSED);
    detail(first, XIAOTAI_CLOUD_SERVICE_RTC_END_LOCAL);
    on_owner(read_status);
    CHECK(s_call.state == XIAOTAI_CALL_DIALING);
    state(second, XIAOTAI_CLOUD_SERVICE_RTC_ENDED);
    state(second, XIAOTAI_CLOUD_SERVICE_RTC_CLOSED);
    on_owner(read_status);
    CHECK(s_call.last_end == XIAOTAI_CALL_END_PEER_REJECT && s_call.ended == 1);
    expected_mode = XIAOTAI_CLOUD_SERVICE_RTC_LISTEN;
    CHECK(!run(do_listen));
    wait_count(&starts, 3);
    state(generation, XIAOTAI_CLOUD_SERVICE_RTC_READY);
    state(generation, XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED);
    on_owner(read_status);
    CHECK(s_call.state == XIAOTAI_CALL_TALKING && connects == 2);
    state(generation, XIAOTAI_CLOUD_SERVICE_RTC_ENDED);
    on_owner(read_status);
    CHECK(s_call.last_end == XIAOTAI_CALL_END_NETWORK && s_call.ended == 2);
    expected_mode = XIAOTAI_CLOUD_SERVICE_RTC_DIAL;
    reject_connect = true;
    CHECK(!run(do_dial_ref));
    wait_count(&starts, 4);
    state(generation, XIAOTAI_CLOUD_SERVICE_RTC_READY);
    wait_count(&drains, 12);
    on_owner(read_status);
    CHECK(connects == 3 && s_call.state == XIAOTAI_CALL_IDLE && s_call.ended == 3);
    CHECK(s_call.last_end == XIAOTAI_CALL_END_FAILED);
    CHECK(!s_call.stale_events); /* room events belong to another subscriber */
    reject_connect = false;
    CHECK(!run(do_join_ref));
    wait_count(&starts, 5);
    state(generation, XIAOTAI_CLOUD_SERVICE_RTC_READY);
    wait_count(&connects, 4);
    state(generation, XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED);
    wait_count(&joins, 2);
    /* Reset while joined. The borrowed session expires at reset return. */
    xiaotai_framework_reset();
    released = true;
    CHECK(drains == 15 && leaves == 2);
    CHECK(!xiaotai_call_configure_cloud(&call));
    CHECK(!xiaotai_intercom_configure_cloud(&room_cfg));
    CHECK(!xiaotai_framework_start(&s_framework));
    released = false;
    CHECK(!run(do_dial_ref));
    wait_count(&starts, 6);
    /* Reset before READY must not submit connect or keep the slot busy. */
    xiaotai_framework_reset();
    released = true;
    CHECK(drains == 18 && connects == 4);
}

int main(void)
{
    CHECK(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);
    s_modules[0] = xiaotai_call_module();
    s_modules[1] = xiaotai_ai_chat_module();
    s_modules[2] = xiaotai_intercom_module();
    s_modules[3] = &RECORDER;
    const xiaotai_call_config_t config = {.device_id = "dev"};
    CHECK(xiaotai_call_configure(&config) == XIAOTAI_OK);
    call_use_sim(&s_loop);
    CHECK(xiaotai_intercom_configure_cloud(NULL) == XIAOTAI_ERR_INVALID_ARG);
    const xiaotai_intercom_config_t room_config = {
        .device_id = "dev", .audio_out = room_audio};
    CHECK(xiaotai_intercom_configure(&room_config) == XIAOTAI_OK);
    intercom_use_sim(&s_room_loop);
    CHECK(xiaotai_framework_start(&s_framework) == XIAOTAI_OK);

    join_members_floor();
    incoming_call();
    endings();
    room_media();
    xiaotai_framework_reset();
    cloud_replay();
    puts("core_intercom: ok");
    return 0;
}
