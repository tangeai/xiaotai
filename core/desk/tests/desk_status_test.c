// SPDX-License-Identifier: MIT
/* The desk's live status on the host: every input event changes the snapshot
 * once and tells the watcher, repeats that change nothing are ignored, and
 * the lines a screen shows follow the snapshot, the AI chat's state, emotion
 * and last subtitle (in ASCII) included. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/ai_chat.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/intercom.h"
#include "xiaotai/desk_status.h"
#include "xiaotai/port/os.h"

static xiaotai_signal_t s_handled;
static unsigned s_watched;
static uint32_t s_watched_revision;

static void handled(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&s_handled);
}

/* Waits until the business task handled everything queued so far. */
static void settle(void)
{
    assert(xiaotai_run(handled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_handled, 2000));
}

static void watcher(const xiaotai_desk_status_t *status, void *ctx)
{
    assert(ctx == &s_watched);
    ++s_watched;
    s_watched_revision = status->revision;
}

static void say(const char *text, void *ctx)
{
    (void)ctx;
    printf("  [desk] %s\n", text);
}

static void net(const char *name, int32_t generation)
{
    const xiaotai_args_t args = {.value = generation};
    assert(xiaotai_event_emit(name, &args, NULL, 0) == XIAOTAI_OK);
}

static xiaotai_desk_status_t now(void)
{
    xiaotai_desk_status_t s;
    xiaotai_desk_status_get(&s);
    return s;
}

static uint8_t s_tone;
static char s_line[XIAOTAI_DESK_STATUS_LINE_MAX];

/* Text of line index now (its tone in s_tone). */
static const char *lines_now(size_t index)
{
    xiaotai_desk_status_t s = now();
    xiaotai_desk_status_line_t lines[XIAOTAI_DESK_STATUS_LINES];
    xiaotai_desk_status_lines(&s, lines);
    memcpy(s_line, lines[index].text, sizeof s_line);
    s_tone = lines[index].tone;
    return s_line;
}

static void expect_line(size_t index, const char *text, xiaotai_desk_tone_t tone)
{
    xiaotai_desk_status_t s = now();
    xiaotai_desk_status_line_t lines[XIAOTAI_DESK_STATUS_LINES];
    xiaotai_desk_status_lines(&s, lines);
    if (strcmp(lines[index].text, text) || lines[index].tone != tone) {
        fprintf(stderr, "line %zu: \"%s\" tone %u, expected \"%s\" tone %u\n", index, lines[index].text,
                (unsigned)lines[index].tone, text, (unsigned)tone);
        assert(0);
    }
}

int main(void)
{
    /* Before the desk runs: a blank snapshot. */
    xiaotai_desk_status_t s = now();
    assert(s.revision == 0 && s.touch_x == -1 && s.key_presses == 0);
    xiaotai_desk_status_line_t lines[XIAOTAI_DESK_STATUS_LINES];
    xiaotai_desk_status_lines(NULL, lines);
    assert(!strcmp(lines[1].text, "WI-FI  --"));

    assert(xiaotai_signal_init(&s_handled) == XIAOTAI_OK);
    xiaotai_desk_status_watch(watcher, &s_watched);
    const xiaotai_module_t *modules[] = {xiaotai_call_module(), xiaotai_ai_chat_module(), xiaotai_intercom_module(), xiaotai_desk_module(say, NULL)};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 4};
    assert(xiaotai_desk_use_loopback() == XIAOTAI_OK);
    assert(xiaotai_framework_start(&config) == XIAOTAI_OK);
    settle();
    s = now();
    assert(s.revision == 1 && s_watched == 0);
    expect_line(0, "XIAOTAI 3.0 ", XIAOTAI_DESK_TONE_TITLE);
    expect_line(3, "DISPLAY --  AUDIO --  CAMERA --", XIAOTAI_DESK_TONE_PLAIN);

    /* Board name: upper case in the title; the same name again is no change. */
    assert(xiaotai_desk_report_board("Sample board") == XIAOTAI_OK);
    assert(xiaotai_desk_report_board("Sample board") == XIAOTAI_OK);
    settle();
    assert(now().revision == 2 && s_watched == 1 && s_watched_revision == 2);
    expect_line(0, "XIAOTAI 3.0 SAMPLE BOARD", XIAOTAI_DESK_TONE_TITLE);

    /* Parts: one change each, a repeat and an unknown name change nothing. */
    assert(xiaotai_desk_report_part(XIAOTAI_DESK_DISPLAY, XIAOTAI_DESK_PART_READY) == XIAOTAI_OK);
    assert(xiaotai_desk_report_part(XIAOTAI_DESK_AUDIO, XIAOTAI_DESK_PART_READY) == XIAOTAI_OK);
    assert(xiaotai_desk_report_part(XIAOTAI_DESK_DISPLAY, XIAOTAI_DESK_PART_READY) == XIAOTAI_OK);
    assert(xiaotai_desk_report_part(XIAOTAI_DESK_PARTS, XIAOTAI_DESK_PART_READY) == XIAOTAI_ERR_INVALID_ARG);
    const xiaotai_args_t odd = {.value = XIAOTAI_DESK_PART_READY, .text = "speaker"};
    assert(xiaotai_event_emit(XIAOTAI_DESK_EVENT_PART, &odd, NULL, 0) == XIAOTAI_OK);
    settle();
    assert(now().revision == 4 && s_watched == 3);
    expect_line(3, "DISPLAY OK  AUDIO OK  CAMERA --", XIAOTAI_DESK_TONE_PLAIN);
    assert(xiaotai_desk_report_part(XIAOTAI_DESK_CAMERA, XIAOTAI_DESK_PART_READY) == XIAOTAI_OK);
    settle();
    expect_line(3, "DISPLAY OK  AUDIO OK  CAMERA OK", XIAOTAI_DESK_TONE_GOOD);
    assert(xiaotai_desk_report_part(XIAOTAI_DESK_CAMERA, XIAOTAI_DESK_PART_FAILED) == XIAOTAI_OK);
    settle();
    expect_line(3, "DISPLAY OK  AUDIO OK  CAMERA FAIL", XIAOTAI_DESK_TONE_BAD);

    /* Network: up, the same address again, a new address, down, down again. */
    expect_line(1, "WI-FI  --", XIAOTAI_DESK_TONE_PLAIN);
    net("net.up", 1);
    net("net.up", 1);
    settle();
    s = now();
    assert(s.network_up && s.network_generation == 1 && s.network_ups == 1);
    expect_line(1, "WI-FI  UP  ADDRESS #1", XIAOTAI_DESK_TONE_GOOD);
    const uint32_t before = now().revision;
    net("net.up", 2);
    net("net.down", 0);
    net("net.down", 0);
    settle();
    s = now();
    assert(!s.network_up && s.network_ups == 2 && s.network_downs == 1 && s.revision == before + 2);
    expect_line(1, "WI-FI  DOWN", XIAOTAI_DESK_TONE_BAD);
    expect_line(2, "UP 2  DOWN 1", XIAOTAI_DESK_TONE_QUIET);

    /* Keys and touches: every report counts; the last touch's place is kept. */
    assert(xiaotai_desk_report_part(XIAOTAI_DESK_KEY, XIAOTAI_DESK_PART_READY) == XIAOTAI_OK);
    assert(xiaotai_desk_report_part(XIAOTAI_DESK_TOUCH, XIAOTAI_DESK_PART_READY) == XIAOTAI_OK);
    settle();
    expect_line(5, "TOUCH OK  0", XIAOTAI_DESK_TONE_GOOD);
    for (unsigned i = 0; i < 3; ++i) assert(xiaotai_desk_report_key("main") == XIAOTAI_OK);
    assert(xiaotai_desk_report_touch(12, 300) == XIAOTAI_OK);
    assert(xiaotai_desk_report_touch(479, 0) == XIAOTAI_OK);
    settle();
    s = now();
    assert(s.key_presses == 3 && s.touches == 2 && s.touch_x == 479 && s.touch_y == 0);
    expect_line(4, "KEY OK  PRESSES 3", XIAOTAI_DESK_TONE_GOOD);
    expect_line(5, "TOUCH OK  2 AT 479,0", XIAOTAI_DESK_TONE_GOOD);
    assert(s_watched_revision == s.revision);

    /* The call line follows the call module: ringing, answered, hung up. */
    assert(!strncmp(lines_now(6), "CALL IDLE  ENDED 0  UPD ", 24));
    static const char *const steps[] = {"desk.ring", "desk.answer", "desk.hangup"};
    static const char *const shown[] = {"CALL RINGING  ENDED 0", "CALL TALKING  ENDED 0", "CALL IDLE  ENDED 1"};
    static const xiaotai_desk_tone_t tones[] = {XIAOTAI_DESK_TONE_PLAIN, XIAOTAI_DESK_TONE_GOOD,
                                                XIAOTAI_DESK_TONE_QUIET};
    for (size_t i = 0; i < 3; ++i) {
        assert(xiaotai_intent_post(steps[i], NULL) == XIAOTAI_OK);
        settle();
        settle();
        assert(!strncmp(lines_now(6), shown[i], strlen(shown[i])) && s_tone == tones[i]);
    }
    s = now();
    assert(s.call == XIAOTAI_CALL_IDLE && s.calls_ended == 1);

    /* The AI lines follow the chat: idle, listening, speaking with its
     * emotion and sentence, paused by a call, listening again. */
    expect_line(7, "AI IDLE", XIAOTAI_DESK_TONE_QUIET);
    expect_line(8, "SAYS --", XIAOTAI_DESK_TONE_QUIET);
    assert(xiaotai_intent_post("desk.ai", NULL) == XIAOTAI_OK);
    settle();
    settle();
    expect_line(7, "AI LISTENING", XIAOTAI_DESK_TONE_PLAIN);
    assert(xiaotai_intent_post("desk.speak", NULL) == XIAOTAI_OK);
    settle();
    settle();
    expect_line(7, "AI SPEAKING  HAPPY", XIAOTAI_DESK_TONE_GOOD);
    expect_line(8, "SAYS HOW CAN I HELP?", XIAOTAI_DESK_TONE_PLAIN);
    assert(now().ai_sentences == 2);
    /* A sentence that is not ASCII: one '?' per character, cut to the line. */
    const char *other = "你好，Xiaotai 在这里。This sentence is far too long for one line.";
    const xiaotai_args_t subtitle = {.value = 3};
    assert(xiaotai_event_emit(XIAOTAI_AI_CHAT_EVENT_SUBTITLE, &subtitle, other, strlen(other) + 1U) == XIAOTAI_OK);
    settle();
    expect_line(8, "SAYS ???XIAOTAI ????THIS SENTENCE IS F", XIAOTAI_DESK_TONE_PLAIN);
    assert(xiaotai_intent_post("desk.ring", NULL) == XIAOTAI_OK);
    assert(xiaotai_intent_post("desk.answer", NULL) == XIAOTAI_OK);
    settle();
    settle();
    expect_line(7, "AI PAUSED BY CALL", XIAOTAI_DESK_TONE_PLAIN);
    assert(xiaotai_intent_post("desk.hangup", NULL) == XIAOTAI_OK);
    assert(xiaotai_intent_post("desk.ai", NULL) == XIAOTAI_OK);
    settle();
    settle();
    expect_line(7, "AI LISTENING  HAPPY", XIAOTAI_DESK_TONE_PLAIN);
    s = now();
    assert(s.ai == XIAOTAI_AI_CHAT_LISTENING && !s.ai_paused_by_call && s.calls_ended == 2);

    /* Every line fits and is printable upper-case ASCII. */
    xiaotai_desk_status_lines(&s, lines);
    for (size_t i = 0; i < XIAOTAI_DESK_STATUS_LINES; ++i) {
        const size_t length = strlen(lines[i].text);
        assert(length < XIAOTAI_DESK_STATUS_LINE_MAX);
        for (size_t c = 0; c < length; ++c)
            assert(lines[i].text[c] >= 0x20 && lines[i].text[c] <= 0x7e &&
                   !(lines[i].text[c] >= 'a' && lines[i].text[c] <= 'z'));
        printf("  | %s\n", lines[i].text);
    }

    xiaotai_framework_reset();
    puts("desk_status: OK");
    return 0;
}
