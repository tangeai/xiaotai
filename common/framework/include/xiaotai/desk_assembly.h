// SPDX-License-Identifier: MIT
#pragma once
/* Boot-assembly contract of the desktop samples, next to
 * xiaotai/live_assembly.h for the live products. L1 app/desk_console starts
 * the desk business (call, AI chat, intercom, desk and signalling bridge over
 * the loopback transport, no network) without including an L2 header. L2
 * core/bridge defines the function.
 *
 * Task tags follow xiaotai/framework.h ([glue], [owner], [any]). */
#include <stddef.h>

#include "xiaotai/app_start.h"
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Where the business delivers its output. Both functions are required. They
 * run on the business task, so they must return soon and must not wait for
 * that task. Their text is valid during the call only. */
typedef struct xiaotai_desk_front {
    /* [owner] One outcome as a line of UTF-8 text without a line end. */
    void (*say)(const char *text, void *ctx);
    /* [owner] One frame the device sends: length bytes of JSON. Any result but
     * XIAOTAI_OK counts as a send failure; the frame is not sent again. */
    xiaotai_err_t (*publish)(const char *json, size_t length, void *ctx);
    void *ctx; /* handed to both, may be NULL */
} xiaotai_desk_front_t;

/* How the user starts an AI chat on this product. Static strings. */
typedef struct xiaotai_desk_chat_entry {
    const char *name;    /* "touch-screen", "screen-keys", "voice-keys" or "none" */
    const char *profile; /* the interaction profile it matches */
    const char *start;   /* how the user starts and ends a chat */
} xiaotai_desk_chat_entry_t;

/* [glue] Starts the framework with the desk's modules, using the device
 * profile, board title and needs of info, and fills *chat for these needs.
 * Returns once the business task runs.
 *
 * Ownership: info and *front are read during the call only (*front is copied);
 * front's functions and ctx must stay valid until xiaotai_framework_reset()
 * returns. The caller ends the desk with xiaotai_framework_reset(), after
 * which it may be started again.
 *
 * Every error leaves *chat untouched:
 *   XIAOTAI_ERR_INVALID_ARG    a NULL pointer, function or board_title, or a
 *                              device profile the protocol refuses (version not
 *                              x.y.z, x.y.z-rc.N or x.y.z-dev; chip or board
 *                              empty; a text too long). Nothing was started.
 *   XIAOTAI_ERR_INVALID_STATE  the framework already runs; it is unaffected.
 *   other                      from xiaotai_framework_start() or the loopback
 *                              transport; the desk is not usable. */
xiaotai_err_t xiaotai_desk_assembly_start(const xiaotai_app_info_t *info,
                                          const xiaotai_desk_front_t *front,
                                          xiaotai_desk_chat_entry_t *chat);

#ifdef __cplusplus
}
#endif
