// SPDX-License-Identifier: MIT
#pragma once
/* Live status of the desk sample: one snapshot of what the device's parts and
 * its link are doing, kept by the desk module (xiaotai/desk.h) on the
 * framework's business task and shown by whatever front end the product has
 * (a console, a screen).
 *
 * Inputs are framework events, so any task may report and the business task
 * alone changes the snapshot:
 *   net.up / net.down   the network engine's events, by name (as the desk);
 *                       an address announced again with the same generation
 *                       is not a new connection
 *   desk.part           args.text: a part name (display, audio, camera, key,
 *                       touch), args.value: xiaotai_desk_part_state_t
 *   desk.key            one key press; args.text: the key's role
 *   desk.touch          one touch; args.value: x << 16 | y
 *   desk.board          args.text: the board's name for the title
 *   ai_chat.state / ai_chat.subtitle / ai_chat.emotion
 *                       the AI chat's events (xiaotai/ai_chat.h): its state,
 *                       its last sentence and emotion
 *   intercom.state / intercom.ended
 *                       the intercom room's events (xiaotai/intercom.h): its
 *                       state, members and who talks
 * The xiaotai_desk_report_*() helpers below emit them.
 *
 * Output: xiaotai_desk_status_get() copies the snapshot on any task;
 * revision advances with every change, so a renderer that remembers the
 * revision it drew knows whether to draw again. The watcher (one, optional)
 * runs on the business task after each change and must only hand the work
 * on (signal a render task). xiaotai_desk_status_lines() turns a snapshot
 * into the lines a screen shows, in ASCII so the smallest bitmap font can
 * draw them; the console prints the same lines.
 *
 * Plain C11 on the framework and port headers: no screen library, no
 * platform header. The same source runs in the Windows sample and on boards. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/desk_ui_contract.h" /* the snapshot, its lines and the reported inputs */
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_DESK_EVENT_PART "desk.part"
#define XIAOTAI_DESK_EVENT_KEY "desk.key"
#define XIAOTAI_DESK_EVENT_TOUCH "desk.touch"
#define XIAOTAI_DESK_EVENT_BOARD "desk.board"

/* [owner] After each change, with the new snapshot. */
typedef void (*xiaotai_desk_status_fn)(const xiaotai_desk_status_t *status, void *ctx);

/* [glue] Before xiaotai_framework_start(); NULL removes it. */
void xiaotai_desk_status_watch(xiaotai_desk_status_fn watcher, void *ctx);

/* [any] Emit the events above; key and touch: xiaotai/desk_ui_contract.h. */
xiaotai_err_t xiaotai_desk_report_part(xiaotai_desk_part_t part, xiaotai_desk_part_state_t state);
xiaotai_err_t xiaotai_desk_report_board(const char *name);

#ifdef __cplusplus
}
#endif
