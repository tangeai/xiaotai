// SPDX-License-Identifier: MIT
#pragma once
/* Sample business of 3.0: an AI conversation and a phone-like call share the
 * microphone on the framework's business task.
 *
 * Intents: desk.ai (start or resume the AI chat), desk.speak (the AI answers:
 * subtitles and an emotion), desk.ring (an incoming call from
 * XIAOTAI_DESK_PEER), desk.answer, desk.reject, desk.hangup, desk.media (sends
 * XIAOTAI_DESK_MEDIA_FRAMES frames of a 500 Hz tone through the talking call
 * and says how many came back over PCMA 8 kHz and their RMS). The call is the
 * call module's (core/call, xiaotai/call.h; module "call"), the AI chat the
 * ai_chat module's (core/ai_chat, xiaotai/ai_chat.h; module "ai_chat"); the
 * desk depends on both. A call rings into an idle device, waits as a notice
 * while the AI listens or speaks (answering pauses the AI and takes its audio,
 * rejecting leaves it as it was), refuses a second call and ends by itself
 * after XIAOTAI_DESK_RING_MS unless answered. Activities: the chat's "ai"
 * (rank 1) and the call's "call" (rank 3), so the AI cannot start during a
 * call. The AI's subtitles and emotions are said as they arrive.
 *
 * Network: the desk follows the link through the framework's event bus, by
 * the event names the network engine publishes (XIAOTAI_EVENT_NET_UP "net.up"
 * and XIAOTAI_EVENT_NET_DOWN "net.down" in xiaotai/net.h), so it builds where
 * there is no network engine (the Windows sample) and only hears nothing
 * there. Each new address and each loss is said once; the same address
 * announced again is not repeated. Both reach the front end through say.
 *
 * Plain C on the public framework (common/framework), core/call, core/ai_chat, net/rtc and
 * port headers only; the same source runs in the Windows sample and on the
 * boards. */
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/framework.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_DESK_RING_MS 2000U
#define XIAOTAI_DESK_PEER "desk peer"
#define XIAOTAI_DESK_MEDIA_FRAMES 25U
/* What the AI says on desk.speak (ASCII, so the status panel shows it whole). */
#define XIAOTAI_DESK_AI_HELLO "Hello, I am Xiaotai."
#define XIAOTAI_DESK_AI_HELP "How can I help?"
#define XIAOTAI_DESK_AI_MORE "Still here."

/* The call audio the desk heard back (its audio_out): frames, samples and
 * the sum of their squares, since the module started. */
typedef struct {
    uint32_t frames;
    uint64_t samples;
    uint64_t energy;
} xiaotai_desk_heard_t;

/* [owner] Receives every outcome as one line of text. */
typedef void (*xiaotai_desk_say_fn)(const char *text, void *ctx);

/* The desk as a framework module. say must stay valid while the framework
 * runs; a later call replaces it. */
const xiaotai_module_t *xiaotai_desk_module(xiaotai_desk_say_fn say, void *ctx);

/* [glue] Before xiaotai_framework_start(): gives the call module the desk's
 * loopback RTC backend (xiaotai/rtc_loopback.h, no network) and the desk's
 * ring time. A product with a real RTC package configures the call module
 * itself instead. */
xiaotai_err_t xiaotai_desk_use_loopback(void);

/* A protocol frame (xiaotai/protocol.h) on its way to the desk: the event's
 * data is the parsed xiaotai_protocol_frame_t. */
#define XIAOTAI_DESK_EVENT_FRAME "desk.frame"

/* [any] One protocol frame for the desk, as it came (JSON, length bytes):
 * parsed here and applied on the business task. Call frames drive the call
 * module: call.incoming announces a call from its peer, call.accept and
 * call.reject answer the ringing or waiting call, call.hangup ends the call
 * (before it was accepted: the caller gave up); their session is the call
 * module's, 0 for the current call. AI captions drive the AI chat: a complete
 * sentence of the AI (is_final) becomes a subtitle with its emotion, the
 * first one of a turn ends the user's turn; a part of a sentence and the
 * user's own words are only said. A device profile is said. The parse result
 * of xiaotai_protocol_parse() comes back (the frame is dropped then), or
 * the framework's when the queue is full. */
xiaotai_err_t xiaotai_desk_frame(const char *text, size_t length);

/* [owner] What the desk heard back so far (with xiaotai_desk_use_loopback). */
void xiaotai_desk_heard(xiaotai_desk_heard_t *heard);

/* The root mean square of samples whose squares sum to energy; 0 for none. */
uint32_t xiaotai_desk_rms(uint64_t energy, uint64_t samples);

#ifdef __cplusplus
}
#endif
