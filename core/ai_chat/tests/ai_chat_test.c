// SPDX-License-Identifier: MIT
/* AI chat on the real framework with the call module over the loopback RTC
 * backend: the states and their events (subtitles with their payload,
 * emotions), refused transitions, a user pause, and the call linkage (Q4):
 * a call arriving while the AI speaks becomes a notice and is not lost, the
 * AI keeps speaking; rejecting it leaves the AI as it was; answering it
 * revokes the AI's audio lease (the chat pauses) and the AI cannot take the
 * audio back until the call ended. Then the interaction fallback for three
 * product configurations: screen and touch, screen and keys, no screen. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/ai_chat.h"
#include "xiaotai/call.h"
#include "xiaotai/framework.h"
#include "xiaotai/needs.h"
#include "xiaotai/port/os.h"
#include "xiaotai/rtc_loopback.h"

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
    char data[XIAOTAI_AI_CHAT_SUBTITLE_MAX];
} record_t;

static record_t s_records[64];
static size_t s_count, s_seen;
static xiaotai_signal_t s_sync;
static xiaotai_rtc_loopback_t s_loop;

static void on_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (s_count >= sizeof s_records / sizeof s_records[0]) return;
    record_t *r = &s_records[s_count++];
    memset(r, 0, sizeof *r);
    snprintf(r->name, sizeof r->name, "%s", event->name);
    r->value = event->args.value;
    snprintf(r->text, sizeof r->text, "%s", event->args.text);
    if (event->data && event->size && event->size <= sizeof r->data) memcpy(r->data, event->data, event->size);
}

static xiaotai_err_t recorder_init(void)
{
    static const char *const names[] = {XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_EVENT_SUBTITLE,
                                        XIAOTAI_AI_CHAT_EVENT_EMOTION, XIAOTAI_EVENT_CALL_RINGING,
                                        XIAOTAI_EVENT_CALL_WAITING, XIAOTAI_EVENT_CALL_CONNECTED,
                                        XIAOTAI_EVENT_CALL_ENDED};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        const xiaotai_err_t err = xiaotai_event_subscribe(names[i], on_event, NULL);
        if (err != XIAOTAI_OK) return err;
    }
    return XIAOTAI_OK;
}

static void framework_restart(void) {}
static const xiaotai_module_t RECORDER = {.name = "recorder", .init = recorder_init};
static const xiaotai_module_t *s_modules[3];
static xiaotai_framework_config_t s_framework = {
    .modules = s_modules, .module_count = 3, .restart = framework_restart, .reserve_owner_terminal = true};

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
    CHECK(xiaotai_run(job_runner, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_sync, 3000));
}

static xiaotai_err_t s_result;
static uint32_t s_session;
static xiaotai_ai_chat_status_t s_chat;
static xiaotai_call_status_t s_call;
static const char *s_current_name;
static uint32_t s_current;
static char s_long[XIAOTAI_AI_CHAT_SUBTITLE_MAX + 1];

static void read_status(void)
{
    xiaotai_ai_chat_status(&s_chat);
    xiaotai_call_status(&s_call);
    s_current_name = NULL;
    s_current = xiaotai_activity_current(&s_current_name);
}
static void do_listen(void) { s_result = xiaotai_ai_chat_listen(); }
static void do_think(void) { s_result = xiaotai_ai_chat_think(); }
static void do_greet(void) { s_result = xiaotai_ai_chat_say("Hello, I am Xiaotai.", "happy"); }
static void do_help(void) { s_result = xiaotai_ai_chat_say("How can I help?", NULL); }
static void do_more(void) { s_result = xiaotai_ai_chat_say("我还在说话。", "calm"); }
static void do_say_null(void) { s_result = xiaotai_ai_chat_say(NULL, NULL); }
static void do_say_empty(void) { s_result = xiaotai_ai_chat_say("", NULL); }
static void do_say_long(void) { s_result = xiaotai_ai_chat_say(s_long, NULL); }
static void do_say_bad_emotion(void) { s_result = xiaotai_ai_chat_say("Hi.", "a-much-too-long-emotion"); }
static void do_pause(void) { s_result = xiaotai_ai_chat_pause(); }
static void do_resume(void) { s_result = xiaotai_ai_chat_resume(); }
static void do_stop(void) { xiaotai_ai_chat_stop(); }
static void do_announce(void) { s_result = xiaotai_call_announce("peer", NULL, &s_session); }
static void do_accept(void) { s_result = xiaotai_call_accept(s_session); }
static void do_reject(void) { s_result = xiaotai_call_reject(s_session); }
static void do_hangup(void) { s_result = xiaotai_call_hangup(s_session); }

static xiaotai_err_t run(job_fn fn)
{
    s_result = XIAOTAI_FAIL;
    on_owner(fn);
    return s_result;
}

static const xiaotai_ai_chat_status_t *chat(void)
{
    on_owner(read_status);
    return &s_chat;
}

/* The next record is name with value (when value >= 0) and text (when not NULL). */
static const record_t *expect(const char *name, int32_t value, const char *text)
{
    CHECK(s_seen < s_count);
    const record_t *r = &s_records[s_seen++];
    if (strcmp(r->name, name) || (value >= 0 && r->value != value) || (text && strcmp(r->text, text))) {
        fprintf(stderr, "record %zu: %s %d \"%s\", expected %s %d \"%s\"\n", s_seen - 1, r->name, (int)r->value,
                r->text, name, (int)value, text ? text : "*");
        exit(1);
    }
    return r;
}
static void expect_quiet(void) { CHECK(s_seen == s_count); }

static void states_and_events(void)
{
    CHECK(chat()->state == XIAOTAI_AI_CHAT_IDLE && !s_chat.holds_audio && s_current == 0);
    /* Refused from IDLE. */
    CHECK(run(do_think) == XIAOTAI_ERR_INVALID_STATE && run(do_greet) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(run(do_pause) == XIAOTAI_ERR_INVALID_STATE && run(do_resume) == XIAOTAI_ERR_INVALID_STATE);
    expect_quiet();

    CHECK(run(do_listen) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_LISTENING, "listening");
    CHECK(chat()->state == XIAOTAI_AI_CHAT_LISTENING && s_chat.holds_audio && s_chat.chats == 1);
    CHECK(s_current && !strcmp(s_current_name, "ai"));
    CHECK(run(do_listen) == XIAOTAI_OK); /* already listening: nothing happens */
    CHECK(run(do_greet) == XIAOTAI_ERR_INVALID_STATE && run(do_resume) == XIAOTAI_ERR_INVALID_STATE);
    expect_quiet();

    CHECK(run(do_think) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_THINKING, "thinking");
    CHECK(run(do_think) == XIAOTAI_ERR_INVALID_STATE && run(do_listen) == XIAOTAI_ERR_INVALID_STATE);
    /* Bad sentences change nothing. */
    memset(s_long, 'a', sizeof s_long - 1U);
    CHECK(run(do_say_null) == XIAOTAI_ERR_INVALID_ARG && run(do_say_empty) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(run(do_say_long) == XIAOTAI_ERR_INVALID_ARG && run(do_say_bad_emotion) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(chat()->state == XIAOTAI_AI_CHAT_THINKING && s_chat.sentences == 0);
    expect_quiet();
    /* The longest sentence that fits goes through whole as the payload. */
    s_long[XIAOTAI_AI_CHAT_SUBTITLE_MAX - 1U] = 0;
    CHECK(run(do_say_long) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_SPEAKING, "speaking");
    const record_t *long_one = expect(XIAOTAI_AI_CHAT_EVENT_SUBTITLE, 1, NULL);
    CHECK(strlen(long_one->data) == XIAOTAI_AI_CHAT_SUBTITLE_MAX - 1U && strlen(long_one->text) == XIAOTAI_ARG_TEXT_MAX - 1U);

    /* Sentences of one turn, numbered; an emotion comes before its sentence. */
    CHECK(run(do_greet) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_EMOTION, -1, "happy");
    CHECK(!strcmp(expect(XIAOTAI_AI_CHAT_EVENT_SUBTITLE, 2, "Hello, I am Xiaotai.")->data, "Hello, I am Xiaotai."));
    CHECK(run(do_help) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_SUBTITLE, 3, "How can I help?");
    CHECK(chat()->state == XIAOTAI_AI_CHAT_SPEAKING && !strcmp(s_chat.subtitle, "How can I help?"));
    CHECK(!strcmp(s_chat.emotion, "happy") && s_chat.turn_sentences == 3 && s_chat.sentences == 3);
    CHECK(s_chat.emotions == 1 && s_chat.turns == 1);

    /* The turn is over: listening again, the subtitle stays until the next. */
    CHECK(run(do_listen) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_LISTENING, "listening");
    CHECK(chat()->turn_sentences == 0 && !strcmp(s_chat.subtitle, "How can I help?") && s_chat.chats == 1);

    /* A user pause gives the audio back; resume takes it again. */
    CHECK(run(do_pause) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_PAUSED, "paused:user");
    CHECK(chat()->paused == XIAOTAI_AI_CHAT_PAUSE_USER && !s_chat.holds_audio && s_current == 0);
    CHECK(run(do_pause) == XIAOTAI_ERR_INVALID_STATE && run(do_listen) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(run(do_resume) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_LISTENING, "listening");
    CHECK(chat()->holds_audio && s_chat.paused == XIAOTAI_AI_CHAT_PAUSE_NONE && s_current);

    /* Stop from anywhere; stopping twice says nothing more. */
    on_owner(do_stop);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_IDLE, "idle");
    on_owner(do_stop);
    expect_quiet();
    CHECK(chat()->state == XIAOTAI_AI_CHAT_IDLE && !s_chat.holds_audio && s_current == 0);
}

/* Q4: the AI speaks, a call arrives. */
static void call_while_speaking(void)
{
    CHECK(run(do_listen) == XIAOTAI_OK && run(do_think) == XIAOTAI_OK && run(do_greet) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_LISTENING, NULL);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_THINKING, NULL);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_SPEAKING, NULL);
    expect(XIAOTAI_AI_CHAT_EVENT_EMOTION, -1, "happy");
    expect(XIAOTAI_AI_CHAT_EVENT_SUBTITLE, 1, NULL);

    /* A notice, not lost; the AI keeps the audio and goes on speaking. */
    CHECK(run(do_announce) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_WAITING, -1, NULL);
    CHECK(chat()->state == XIAOTAI_AI_CHAT_SPEAKING && s_chat.holds_audio && !strcmp(s_current_name, "ai"));
    CHECK(s_call.state == XIAOTAI_CALL_WAITING && s_call.waiting_notices == 1);
    CHECK(run(do_more) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_EMOTION, -1, "calm");
    CHECK(!strcmp(expect(XIAOTAI_AI_CHAT_EVENT_SUBTITLE, 2, NULL)->data, "我还在说话。"));

    /* Rejected: the AI is undisturbed. */
    CHECK(run(do_reject) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_ENDED, -1, "rejected");
    expect_quiet();
    CHECK(chat()->state == XIAOTAI_AI_CHAT_SPEAKING && s_chat.holds_audio && s_chat.preempted == 0);
    CHECK(!strcmp(s_current_name, "ai") && s_chat.turn_sentences == 2);

    /* Another call, answered: the AI gives the audio up and pauses. */
    CHECK(run(do_announce) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_WAITING, -1, NULL);
    CHECK(run(do_accept) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_PAUSED, "paused:preempted");
    expect(XIAOTAI_EVENT_CALL_CONNECTED, -1, NULL);
    CHECK(chat()->state == XIAOTAI_AI_CHAT_PAUSED && s_chat.paused == XIAOTAI_AI_CHAT_PAUSE_PREEMPTED);
    CHECK(!s_chat.holds_audio && s_chat.preempted == 1 && !strcmp(s_current_name, "call"));
    CHECK(s_call.state == XIAOTAI_CALL_TALKING && !strcmp(s_chat.subtitle, "我还在说话。"));
    /* During the call the AI cannot take the audio back. */
    CHECK(run(do_resume) == XIAOTAI_ERR_BUSY && run(do_listen) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(run(do_greet) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(chat()->state == XIAOTAI_AI_CHAT_PAUSED && s_chat.busy_refused == 1 && !strcmp(s_current_name, "call"));
    expect_quiet();

    /* The call ends; the chat resumes listening. */
    CHECK(run(do_hangup) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_ENDED, -1, "local");
    CHECK(run(do_resume) == XIAOTAI_OK);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_LISTENING, "listening");
    CHECK(chat()->holds_audio && !strcmp(s_current_name, "ai"));
    on_owner(do_stop);
    expect(XIAOTAI_AI_CHAT_EVENT_STATE, XIAOTAI_AI_CHAT_IDLE, NULL);

    /* A call into an idle device rings and takes the audio: the AI cannot start. */
    CHECK(run(do_announce) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_RINGING, -1, NULL);
    CHECK(run(do_accept) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_CONNECTED, -1, NULL);
    CHECK(run(do_listen) == XIAOTAI_ERR_BUSY);
    CHECK(chat()->state == XIAOTAI_AI_CHAT_IDLE && s_chat.busy_refused == 2 && s_chat.chats == 2);
    CHECK(run(do_hangup) == XIAOTAI_OK);
    expect(XIAOTAI_EVENT_CALL_ENDED, -1, "local");
    expect_quiet();
    CHECK(chat()->events_lost == 0);
}

static void interaction(void)
{
    enum {
        AUDIO = XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_PCM_IN | XIAOTAI_NEED_AUDIO_OUT,
    };
    static const struct {
        const char *product;
        uint32_t needs;
        xiaotai_ai_chat_mode_t mode;
        const char *name, *profile;
        bool subtitles, cues;
    } k_products[] = {
        /* Waveshare P4 basic as generated: screen, touch, keys, camera, network. */
        {"screen+touch", 0x0000033Du, XIAOTAI_AI_CHAT_MODE_TOUCH_SCREEN, "touch-screen", "touch-full", true, false},
        /* A screen without touch, keys to talk. */
        {"screen+keys", AUDIO | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY | XIAOTAI_NEED_NETWORK,
         XIAOTAI_AI_CHAT_MODE_SCREEN_KEYS, "screen-keys", "display-key", true, false},
        /* No screen: a key to talk, spoken cues. */
        {"voice+keys", AUDIO | XIAOTAI_NEED_KEY | XIAOTAI_NEED_NETWORK, XIAOTAI_AI_CHAT_MODE_VOICE_KEYS,
         "voice-keys", "headless-key", false, true},
        /* Touch without a screen is not a touch screen: keys and voice. */
        {"touch-only", AUDIO | XIAOTAI_NEED_TOUCH | XIAOTAI_NEED_KEY, XIAOTAI_AI_CHAT_MODE_VOICE_KEYS, "voice-keys",
         "headless-key", false, true},
        /* No speaker, or nothing to start a chat with. */
        {"no audio", XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH | XIAOTAI_NEED_KEY, XIAOTAI_AI_CHAT_MODE_NONE, "none",
         "", false, false},
        {"screen only", AUDIO | XIAOTAI_NEED_DISPLAY, XIAOTAI_AI_CHAT_MODE_NONE, "none", "", false, false},
    };
    for (size_t i = 0; i < sizeof k_products / sizeof k_products[0]; ++i) {
        const xiaotai_ai_chat_interaction_t m = xiaotai_ai_chat_interaction(k_products[i].needs);
        printf("interaction %-12s needs 0x%08X: %s (%s), %s\n", k_products[i].product, (unsigned)k_products[i].needs,
               m.name, m.profile, m.start);
        CHECK(m.mode == k_products[i].mode && !strcmp(m.name, k_products[i].name));
        CHECK(!strcmp(m.profile, k_products[i].profile) && m.start && *m.start);
        CHECK(m.subtitles_on_screen == k_products[i].subtitles && m.spoken_cues == k_products[i].cues);
    }
}

int main(void)
{
    CHECK(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);
    s_modules[0] = xiaotai_call_module();
    s_modules[1] = xiaotai_ai_chat_module();
    s_modules[2] = &RECORDER;
    const xiaotai_call_config_t config = {.backend = xiaotai_rtc_loopback(&s_loop), .device_id = "dev"};
    CHECK(xiaotai_call_configure(&config) == XIAOTAI_OK);
    CHECK(xiaotai_framework_start(&s_framework) == XIAOTAI_OK);
    CHECK(!strcmp(xiaotai_ai_chat_state_name(XIAOTAI_AI_CHAT_PAUSED), "paused"));
    CHECK(!strcmp(xiaotai_ai_chat_state_name((xiaotai_ai_chat_state_t)99), "unknown"));

    states_and_events();
    call_while_speaking();
    interaction();
    xiaotai_framework_reset();
    puts("core_ai_chat: ok");
    return 0;
}
