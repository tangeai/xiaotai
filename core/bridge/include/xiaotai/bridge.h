// SPDX-License-Identifier: MIT
#pragma once
/* Signalling bridge (L2): carries protocol frames (core/protocol) between the
 * device's presence connection (net/signaling) and the desk (core/desk), so
 * that the service drives the call and the AI chat and hears what the device
 * did, on the framework's business task:
 *
 *   in   presence.frame (the frame topic's text)  -> xiaotai_desk_frame():
 *        call.incoming / accept / reject / hangup drive core/call (an
 *        incoming call from a known contact is named, core/contacts), AI
 *        captions drive core/ai_chat (subtitles and emotions);
 *   out  desk.reply (call.accept, call.reject, call.hangup the device did)
 *        and, each time presence comes online, the device profile with the
 *        build's real version, family, chip, board and hardware revision
 *        -> the product's send function (xiaotai_presence_publish to the
 *        reply topic on a real connection).
 *
 * The bridge follows presence by its event names (XIAOTAI_EVENT_PRESENCE_FRAME
 * "presence.frame" and XIAOTAI_EVENT_PRESENCE_CHANGED "presence.changed" in
 * xiaotai/presence.h) and sends through a function, so it builds without
 * net/ (the Windows sample) and a board can drive it with the same events in
 * process. Module "bridge", after "desk". Plain C11 on the framework, the
 * desk and the protocol layer; no vendor or RTOS types. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/framework.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_BRIDGE_EVENT_FRAME "presence.frame"
#define XIAOTAI_BRIDGE_EVENT_CHANGED "presence.changed"
/* Sends the device profile again (no arguments). */
#define XIAOTAI_BRIDGE_INTENT_PROFILE "bridge.profile"

/* [owner] Sends one frame (length bytes of JSON, valid during the call).
 * Anything but XIAOTAI_OK is counted as a send failure. */
typedef xiaotai_err_t (*xiaotai_bridge_send_fn)(const char *json, size_t length, void *ctx);

typedef struct {
    xiaotai_bridge_send_fn send; /* required */
    void *ctx;
    /* The device profile (copied): version is the build's version text
     * ("3.0.0-dev"; PROJECT_VER, from the repository's VERSION through
     * tools/generate_3_0_config.py); chip and board are required, hw_rev and
     * family may be NULL. */
    const char *version;
    const char *chip;
    const char *board;
    const char *hw_rev;
    const char *family;
} xiaotai_bridge_config_t;

typedef struct {
    uint32_t frames_in;      /* frames handed to the desk */
    uint32_t frames_refused; /* frames the protocol layer refused, or the queue */
    uint32_t frames_out;     /* replies and profiles sent */
    uint32_t profiles;       /* of which, device profiles */
    uint32_t send_failures;
} xiaotai_bridge_stats_t;

/* [glue, before xiaotai_framework_start()] XIAOTAI_ERR_INVALID_ARG, with the
 * bridge left as it was, for a missing send function or a profile the
 * protocol layer refuses (xiaotai_protocol_profile_fill: a version that is
 * not x.y.z, x.y.z-rc.N or x.y.z-dev, an empty chip or board, a text too
 * long). No placeholder is ever sent. */
xiaotai_err_t xiaotai_bridge_configure(const xiaotai_bridge_config_t *config);

/* The bridge as a framework module ("bridge", depends on "desk"). */
const xiaotai_module_t *xiaotai_bridge_module(void);

/* [any] The configured device profile as JSON (terminated) and its length
 * (may be NULL). XIAOTAI_ERR_INVALID_STATE before a configuration;
 * XIAOTAI_ERR_INVALID_SIZE when out is too small. */
xiaotai_err_t xiaotai_bridge_profile(char *out, size_t capacity, size_t *length);

/* [any] Counters since the last configuration. */
void xiaotai_bridge_stats(xiaotai_bridge_stats_t *stats);

#ifdef __cplusplus
}
#endif
