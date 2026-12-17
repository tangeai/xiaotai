// SPDX-License-Identifier: MIT
#pragma once
/* Sample business of 3.0: an AI conversation and an incoming call share the
 * microphone on the framework's business task and give way by priority.
 *
 * Intents: desk.ai (start listening), desk.ring (incoming call, ends by itself
 * after XIAOTAI_DESK_RING_MS unless answered), desk.answer, desk.hangup.
 * Activities: "ai" (rank 1, audio in) and "call" (rank 3, audio in and out),
 * so a call revokes the AI and the AI cannot start during a call.
 *
 * Network: the desk follows the link through the framework's event bus, by
 * the event names the network engine publishes (XIAOTAI_EVENT_NET_UP "net.up"
 * and XIAOTAI_EVENT_NET_DOWN "net.down" in xiaotai/net.h), so it builds where
 * there is no network engine (the Windows sample) and only hears nothing
 * there. Each new address and each loss is said once; the same address
 * announced again is not repeated. Both reach the front end through say.
 *
 * Plain C on the public framework (common/framework) and port headers only;
 * the same source runs in the Windows sample and on the boards. */
#include "xiaotai/framework.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_DESK_RING_MS 2000U

/* [owner] Receives every outcome as one line of text. */
typedef void (*xiaotai_desk_say_fn)(const char *text, void *ctx);

/* The desk as a framework module. say must stay valid while the framework
 * runs; a later call replaces it. */
const xiaotai_module_t *xiaotai_desk_module(xiaotai_desk_say_fn say, void *ctx);

#ifdef __cplusplus
}
#endif
