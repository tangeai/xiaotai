// SPDX-License-Identifier: MIT
#pragma once
/* Sample business of 3.0: an AI conversation and a phone-like call share the
 * microphone on the framework's business task.
 *
 * Intents: desk.ai (start listening), desk.ring (an incoming call from
 * XIAOTAI_DESK_PEER), desk.answer, desk.reject, desk.hangup, desk.media (sends
 * XIAOTAI_DESK_MEDIA_FRAMES frames of a 500 Hz tone through the talking call
 * and says how many came back over PCMA 8 kHz and their RMS). The call is the
 * call module's (core/call, xiaotai/call.h; module "call", which the desk
 * depends on): it rings into an idle device, waits as a notice while the AI
 * listens (answering ends the AI, rejecting keeps it), refuses a second call
 * and ends by itself after XIAOTAI_DESK_RING_MS unless answered. Activities:
 * "ai" (rank 1, audio in) and the module's "call" (rank 3), so the AI cannot
 * start during a call.
 *
 * Network: the desk follows the link through the framework's event bus, by
 * the event names the network engine publishes (XIAOTAI_EVENT_NET_UP "net.up"
 * and XIAOTAI_EVENT_NET_DOWN "net.down" in xiaotai/net.h), so it builds where
 * there is no network engine (the Windows sample) and only hears nothing
 * there. Each new address and each loss is said once; the same address
 * announced again is not repeated. Both reach the front end through say.
 *
 * Plain C on the public framework (common/framework), core/call, net/rtc and
 * port headers only; the same source runs in the Windows sample and on the
 * boards. */
#include <stdint.h>

#include "xiaotai/framework.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_DESK_RING_MS 2000U
#define XIAOTAI_DESK_PEER "desk peer"
#define XIAOTAI_DESK_MEDIA_FRAMES 25U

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

/* [owner] What the desk heard back so far (with xiaotai_desk_use_loopback). */
void xiaotai_desk_heard(xiaotai_desk_heard_t *heard);

/* The root mean square of samples whose squares sum to energy; 0 for none. */
uint32_t xiaotai_desk_rms(uint64_t energy, uint64_t samples);

#ifdef __cplusplus
}
#endif
