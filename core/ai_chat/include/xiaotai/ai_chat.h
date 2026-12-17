// SPDX-License-Identifier: MIT
#pragma once
/* AI chat (L2): the conversation with the AI as a framework module, named
 * "ai_chat", holding the activity "ai" (rank 1, audio in and out) as its
 * audio lease. Plain C11 on the framework and port headers; no vendor, no
 * protocol: whoever talks to the AI service drives the states below and the
 * module keeps the lease, the turn and what the front ends see.
 *
 *   IDLE ──listen──▶ LISTENING ──think──▶ THINKING ──say──▶ SPEAKING
 *                        ▲                                  │  say (next sentence)
 *                        └──────────────listen──────────────┘
 *   LISTENING / THINKING / SPEAKING ──pause, or revoked──▶ PAUSED ──resume──▶ LISTENING
 *   any ──stop──▶ IDLE
 *
 * The lease: listen from IDLE begins the activity (XIAOTAI_ERR_BUSY when a
 * call holds the audio: the AI cannot start during a call). A paused chat has
 * given the audio back; resume takes it again. When a higher-ranked activity
 * takes the audio (a call answered while the AI speaks: xiaotai/call.h), the
 * framework revokes the lease and the chat pauses with
 * XIAOTAI_AI_CHAT_PAUSE_PREEMPTED, keeping its last subtitle; nothing else
 * reaches the audio. A call that only waits (a notice, then rejected) leaves
 * the chat as it was.
 *
 * Events on the framework's bus, for the front ends (L1: a status panel, a
 * console, a voice prompt):
 *   ai_chat.state     args.value: xiaotai_ai_chat_state_t,
 *                     args.text: "<state>" or "paused:<reason>"
 *   ai_chat.subtitle  one sentence the AI speaks: data is the sentence
 *                     (UTF-8, NUL-terminated, up to XIAOTAI_AI_CHAT_SUBTITLE_MAX
 *                     with the terminator), args.value its number in the turn
 *                     from 1, args.text its first bytes
 *   ai_chat.emotion   args.text: the emotion the AI shows ("happy", ...)
 *
 * Interaction fallback: xiaotai_ai_chat_interaction() chooses how a product
 * starts a chat and where its subtitles go from the product's hardware needs
 * (the generated XIAOTAI_PRODUCT_NEEDS_MASK): a touch screen, a screen with
 * keys, or no screen with keys and voice. */
#include <stdbool.h>
#include <stdint.h>

#include "xiaotai/framework.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_AI_CHAT_EVENT_STATE "ai_chat.state"
#define XIAOTAI_AI_CHAT_EVENT_SUBTITLE "ai_chat.subtitle"
#define XIAOTAI_AI_CHAT_EVENT_EMOTION "ai_chat.emotion"
#define XIAOTAI_AI_CHAT_SUBTITLE_MAX 256U
#define XIAOTAI_AI_CHAT_EMOTION_MAX 16U

typedef enum {
    XIAOTAI_AI_CHAT_IDLE = 0,
    XIAOTAI_AI_CHAT_LISTENING,
    XIAOTAI_AI_CHAT_THINKING,
    XIAOTAI_AI_CHAT_SPEAKING,
    XIAOTAI_AI_CHAT_PAUSED,
} xiaotai_ai_chat_state_t;

typedef enum {
    XIAOTAI_AI_CHAT_PAUSE_NONE = 0,
    XIAOTAI_AI_CHAT_PAUSE_USER,      /* xiaotai_ai_chat_pause() */
    XIAOTAI_AI_CHAT_PAUSE_PREEMPTED, /* a higher-ranked activity took the audio */
    XIAOTAI_AI_CHAT_PAUSE_SYSTEM,    /* the system was quiesced */
} xiaotai_ai_chat_pause_t;

/* [glue] The module. */
const xiaotai_module_t *xiaotai_ai_chat_module(void);

/* [owner] From IDLE: takes the audio and listens (XIAOTAI_ERR_BUSY when it is
 * not given). From SPEAKING: the turn is over (or the user talks over the AI),
 * listen again. LISTENING: nothing to do. XIAOTAI_ERR_INVALID_STATE from
 * THINKING and PAUSED (resume a paused chat). */
xiaotai_err_t xiaotai_ai_chat_listen(void);
/* [owner] LISTENING -> THINKING: the user finished speaking. */
xiaotai_err_t xiaotai_ai_chat_think(void);
/* [owner] THINKING or SPEAKING -> SPEAKING: the AI speaks sentence (its
 * subtitle; XIAOTAI_ERR_INVALID_ARG when NULL, empty or too long), showing
 * emotion when not NULL (XIAOTAI_ERR_INVALID_ARG when longer than
 * XIAOTAI_AI_CHAT_EMOTION_MAX - 1). */
xiaotai_err_t xiaotai_ai_chat_say(const char *sentence, const char *emotion);
/* [owner] LISTENING, THINKING or SPEAKING -> PAUSED: gives the audio back. */
xiaotai_err_t xiaotai_ai_chat_pause(void);
/* [owner] PAUSED -> LISTENING: takes the audio again; XIAOTAI_ERR_BUSY when it
 * is not given (the chat stays paused). */
xiaotai_err_t xiaotai_ai_chat_resume(void);
/* [owner] Any state -> IDLE, giving the audio back. */
void xiaotai_ai_chat_stop(void);

typedef struct {
    xiaotai_ai_chat_state_t state;
    xiaotai_ai_chat_pause_t paused;            /* why, while PAUSED */
    bool holds_audio;                          /* the "ai" activity is ours */
    char subtitle[XIAOTAI_AI_CHAT_SUBTITLE_MAX]; /* the last sentence, kept until the next */
    char emotion[XIAOTAI_AI_CHAT_EMOTION_MAX];   /* the last emotion shown, "" before any */
    uint32_t turn_sentences;                   /* sentences in the current turn */
    /* Counters since the module started. */
    uint32_t chats;          /* listens from IDLE that took the audio */
    uint32_t turns;          /* THINKING entered */
    uint32_t sentences, emotions;
    uint32_t busy_refused;   /* listen or resume refused the audio */
    uint32_t preempted;      /* leases revoked by a higher-ranked activity */
    uint32_t events_lost;    /* events the framework queue refused */
} xiaotai_ai_chat_status_t;

/* [owner] */
void xiaotai_ai_chat_status(xiaotai_ai_chat_status_t *status);
const char *xiaotai_ai_chat_state_name(xiaotai_ai_chat_state_t state);

/* ---------------------------------------------------- interaction fallback */

typedef enum {
    XIAOTAI_AI_CHAT_MODE_NONE = 0,     /* no microphone and speaker, or no way to start a chat */
    XIAOTAI_AI_CHAT_MODE_TOUCH_SCREEN, /* screen and touch: a talk button, subtitles on screen */
    XIAOTAI_AI_CHAT_MODE_SCREEN_KEYS,  /* screen without touch: a key talks, subtitles on screen */
    XIAOTAI_AI_CHAT_MODE_VOICE_KEYS,   /* no screen: a key talks, spoken cues, no subtitles shown */
} xiaotai_ai_chat_mode_t;

typedef struct {
    xiaotai_ai_chat_mode_t mode;
    const char *name;     /* "touch-screen", "screen-keys", "voice-keys", "none" */
    const char *profile;  /* the interaction profile it matches (product/interaction/profiles.json) */
    const char *start;    /* how the user starts and ends a chat */
    bool subtitles_on_screen;
    bool spoken_cues;     /* state changes are also announced by sound */
} xiaotai_ai_chat_interaction_t;

/* The interaction for a product with these hardware needs (XIAOTAI_NEED_* of
 * xiaotai/needs.h, as the generator writes XIAOTAI_PRODUCT_NEEDS_MASK). */
xiaotai_ai_chat_interaction_t xiaotai_ai_chat_interaction(uint32_t needs);

#ifdef __cplusplus
}
#endif
