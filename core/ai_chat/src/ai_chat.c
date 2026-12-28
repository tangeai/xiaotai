// SPDX-License-Identifier: MIT
#include "../../live/feature_defaults.h"
#include "xiaotai/ai_chat.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/needs.h"

#if XIAOTAI_FEATURE_AI_TALK
/* Owner task only. */
static struct {
    xiaotai_ai_chat_status_t status;
    uint32_t lease; /* the "ai" activity while we hold it */
} s;

static void emit(const char *name, int32_t value, const char *text, const void *data, size_t size)
{
    xiaotai_args_t args = {.value = value};
    snprintf(args.text, sizeof args.text, "%s", text ? text : "");
    if (xiaotai_event_emit(name, &args, data, size) != XIAOTAI_OK) ++s.status.events_lost;
}

static const char *pause_name(xiaotai_ai_chat_pause_t why)
{
    switch (why) {
    case XIAOTAI_AI_CHAT_PAUSE_USER: return "user";
    case XIAOTAI_AI_CHAT_PAUSE_PREEMPTED: return "preempted";
    case XIAOTAI_AI_CHAT_PAUSE_SYSTEM: return "system";
    default: return "none";
    }
}

static void enter(xiaotai_ai_chat_state_t state, xiaotai_ai_chat_pause_t why)
{
    s.status.state = state;
    s.status.paused = state == XIAOTAI_AI_CHAT_PAUSED ? why : XIAOTAI_AI_CHAT_PAUSE_NONE;
    char text[XIAOTAI_ARG_TEXT_MAX];
    if (state == XIAOTAI_AI_CHAT_PAUSED)
        snprintf(text, sizeof text, "paused:%s", pause_name(why));
    else
        snprintf(text, sizeof text, "%s", xiaotai_ai_chat_state_name(state));
    emit(XIAOTAI_AI_CHAT_EVENT_STATE, (int32_t)state, text, NULL, 0);
}

static void release(void)
{
    if (s.lease) xiaotai_activity_end(s.lease);
    s.lease = 0;
    s.status.holds_audio = false;
}

static void revoked(uint32_t id, xiaotai_revoke_t reason, void *ctx)
{
    (void)ctx;
    if (id != s.lease) return;
    s.lease = 0;
    s.status.holds_audio = false;
    if (reason == XIAOTAI_REVOKE_PREEMPTED) ++s.status.preempted;
    if (s.status.state != XIAOTAI_AI_CHAT_IDLE && s.status.state != XIAOTAI_AI_CHAT_PAUSED)
        enter(XIAOTAI_AI_CHAT_PAUSED,
              reason == XIAOTAI_REVOKE_PREEMPTED ? XIAOTAI_AI_CHAT_PAUSE_PREEMPTED : XIAOTAI_AI_CHAT_PAUSE_SYSTEM);
}

static xiaotai_err_t take_audio(void)
{
    static const xiaotai_activity_t activity = {
        .name = "ai", .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT, .revoked = revoked};
    const xiaotai_err_t err = xiaotai_activity_begin(&activity, &s.lease);
    if (err != XIAOTAI_OK) {
        s.lease = 0;
        if (err == XIAOTAI_ERR_BUSY) ++s.status.busy_refused;
        return err;
    }
    s.status.holds_audio = true;
    return XIAOTAI_OK;
}
#endif

xiaotai_err_t xiaotai_ai_chat_listen(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    switch (s.status.state) {
    case XIAOTAI_AI_CHAT_IDLE: {
        const xiaotai_err_t err = take_audio();
        if (err != XIAOTAI_OK) return err;
        ++s.status.chats;
        break;
    }
    case XIAOTAI_AI_CHAT_SPEAKING: break;
    case XIAOTAI_AI_CHAT_LISTENING: return XIAOTAI_OK;
    default: return XIAOTAI_ERR_INVALID_STATE;
    }
    s.status.turn_sentences = 0;
    enter(XIAOTAI_AI_CHAT_LISTENING, XIAOTAI_AI_CHAT_PAUSE_NONE);
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_ai_chat_think(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    if (s.status.state != XIAOTAI_AI_CHAT_LISTENING) return XIAOTAI_ERR_INVALID_STATE;
    ++s.status.turns;
    s.status.turn_sentences = 0;
    enter(XIAOTAI_AI_CHAT_THINKING, XIAOTAI_AI_CHAT_PAUSE_NONE);
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_ai_chat_say(const char *sentence, const char *emotion)
{
#if XIAOTAI_FEATURE_AI_TALK
    if (!sentence || !*sentence) return XIAOTAI_ERR_INVALID_ARG;
    const size_t length = strlen(sentence);
    if (length >= XIAOTAI_AI_CHAT_SUBTITLE_MAX) return XIAOTAI_ERR_INVALID_ARG;
    if (emotion && strlen(emotion) >= XIAOTAI_AI_CHAT_EMOTION_MAX) return XIAOTAI_ERR_INVALID_ARG;
    if (s.status.state != XIAOTAI_AI_CHAT_THINKING && s.status.state != XIAOTAI_AI_CHAT_SPEAKING)
        return XIAOTAI_ERR_INVALID_STATE;
    if (s.status.state == XIAOTAI_AI_CHAT_THINKING) enter(XIAOTAI_AI_CHAT_SPEAKING, XIAOTAI_AI_CHAT_PAUSE_NONE);
    if (emotion && *emotion) {
        snprintf(s.status.emotion, sizeof s.status.emotion, "%s", emotion);
        ++s.status.emotions;
        emit(XIAOTAI_AI_CHAT_EVENT_EMOTION, 0, emotion, NULL, 0);
    }
    memcpy(s.status.subtitle, sentence, length + 1U);
    ++s.status.sentences;
    ++s.status.turn_sentences;
    emit(XIAOTAI_AI_CHAT_EVENT_SUBTITLE, (int32_t)s.status.turn_sentences, sentence, sentence, length + 1U);
    return XIAOTAI_OK;
#else
    (void)sentence;
    (void)emotion;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_ai_chat_pause(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    const xiaotai_ai_chat_state_t state = s.status.state;
    if (state == XIAOTAI_AI_CHAT_IDLE || state == XIAOTAI_AI_CHAT_PAUSED) return XIAOTAI_ERR_INVALID_STATE;
    release();
    enter(XIAOTAI_AI_CHAT_PAUSED, XIAOTAI_AI_CHAT_PAUSE_USER);
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_ai_chat_resume(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    if (s.status.state != XIAOTAI_AI_CHAT_PAUSED) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t err = take_audio();
    if (err != XIAOTAI_OK) return err;
    s.status.turn_sentences = 0;
    enter(XIAOTAI_AI_CHAT_LISTENING, XIAOTAI_AI_CHAT_PAUSE_NONE);
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

void xiaotai_ai_chat_stop(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    release();
    if (s.status.state != XIAOTAI_AI_CHAT_IDLE) enter(XIAOTAI_AI_CHAT_IDLE, XIAOTAI_AI_CHAT_PAUSE_NONE);
#endif
}

void xiaotai_ai_chat_status(xiaotai_ai_chat_status_t *status)
{
#if XIAOTAI_FEATURE_AI_TALK
    if (status) *status = s.status;
#else
    if (status) *status = (xiaotai_ai_chat_status_t){0};
#endif
}

const char *xiaotai_ai_chat_state_name(xiaotai_ai_chat_state_t state)
{
    switch (state) {
    case XIAOTAI_AI_CHAT_IDLE: return "idle";
    case XIAOTAI_AI_CHAT_LISTENING: return "listening";
    case XIAOTAI_AI_CHAT_THINKING: return "thinking";
    case XIAOTAI_AI_CHAT_SPEAKING: return "speaking";
    case XIAOTAI_AI_CHAT_PAUSED: return "paused";
    }
    return "unknown";
}

static xiaotai_err_t ai_chat_init(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    memset(&s, 0, sizeof s);
#endif
    return XIAOTAI_OK;
}

const xiaotai_module_t *xiaotai_ai_chat_module(void)
{
    static const xiaotai_priority_t ranks[] = {{"ai", 1}, {0}};
    /* No needs of its own: the chat is a state and a lease, the audio is
     * whatever the product wires (none in the Windows sample). */
    static const xiaotai_module_t module = {.name = "ai_chat", .init = ai_chat_init, .activities = ranks};
    return &module;
}

/* ---------------------------------------------------- interaction fallback */

xiaotai_ai_chat_interaction_t xiaotai_ai_chat_interaction(uint32_t needs)
{
    const bool audio = XIAOTAI_FEATURE_AI_TALK && (needs & (XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT)) ==
                       (XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT);
    const bool screen = needs & XIAOTAI_NEED_DISPLAY;
    const bool touch = screen && (needs & XIAOTAI_NEED_TOUCH);
    const bool key = needs & XIAOTAI_NEED_KEY;
    if (audio && touch)
        return (xiaotai_ai_chat_interaction_t){
            .mode = XIAOTAI_AI_CHAT_MODE_TOUCH_SCREEN, .name = "touch-screen", .profile = "touch-full",
            .start = "tap the talk button on screen; tap again to stop", .subtitles_on_screen = true};
    if (audio && screen && key)
        return (xiaotai_ai_chat_interaction_t){
            .mode = XIAOTAI_AI_CHAT_MODE_SCREEN_KEYS, .name = "screen-keys", .profile = "display-key",
            .start = "press the talk key; press again to stop", .subtitles_on_screen = true};
    if (audio && !screen && key)
        return (xiaotai_ai_chat_interaction_t){
            .mode = XIAOTAI_AI_CHAT_MODE_VOICE_KEYS, .name = "voice-keys", .profile = "headless-key",
            .start = "press the talk key (a tone answers); press again to stop", .spoken_cues = true};
    return (xiaotai_ai_chat_interaction_t){.mode = XIAOTAI_AI_CHAT_MODE_NONE, .name = "none", .profile = "",
                                           .start = "no way to start a chat"};
}
