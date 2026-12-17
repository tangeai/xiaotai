// SPDX-License-Identifier: MIT
#pragma once
/* Text front end of the desk sample (xiaotai/desk.h): one command per line,
 * ai | speak | ring | answer | reject | hangup | media | wait, frame <json> (one
 * protocol frame, xiaotai/protocol.h, given to xiaotai_desk_frame(); a refused
 * one is said as "协议帧被拒（...）"), and a fixed self-test script driven by
 * real frames. Shared by
 * the Windows sample (stdin) and the boards (the script at boot). The live
 * status (xiaotai/desk_status.h): key and touch <x> <y> report an input and
 * print its status line, status prints all lines, each as "  [状态] <line>".
 *
 * Signalling (core/bridge, in process): mqtt <json> hands one frame to the
 * bridge as the presence connection does (the "presence.frame" event), online
 * reports the connection up ("presence.changed" 1: the bridge sends the device
 * profile), contacts says what the contacts book holds, bridge prints the
 * bridge's counters (since the signalling script began, or since start). What the bridge sends goes to xiaotai_desk_console_publish
 * ("  [发布] <json>") when the glue gives it as the bridge's send function.
 * A second fixed script of XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS commands runs this
 * chain with the sample contacts (xiaotai_desk_console_contacts). */
#include <stdbool.h>
#include <stddef.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_DESK_CONSOLE_WAIT_MS 2300U
#define XIAOTAI_DESK_CONSOLE_STEPS 20U
#define XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS 11U
/* Longest command line, without its terminator: a protocol frame and "frame ". */
#define XIAOTAI_DESK_CONSOLE_LINE_MAX 1030U

/* Receives every output line, without a line end. */
typedef void (*xiaotai_desk_console_write_fn)(const char *line, void *ctx);

/* [any task but the owner] Once, after xiaotai_framework_start(). */
xiaotai_err_t xiaotai_desk_console_init(xiaotai_desk_console_write_fn write, void *ctx);

/* The say function to give xiaotai_desk_module(): writes "  [主任务] <text>". */
void xiaotai_desk_console_say(const char *text, void *ctx);

/* [any task but the owner] Runs one command and returns after the business
 * task has handled it ("wait" sleeps XIAOTAI_DESK_CONSOLE_WAIT_MS). false: not
 * a desk command, nothing done. */
bool xiaotai_desk_console_run(const char *line);

/* [any task but the owner] Runs the fixed script of XIAOTAI_DESK_CONSOLE_STEPS
 * commands, writing "> <command>", the outputs and one verdict line per step,
 * and returns how many steps produced their expected words. Start from an
 * idle desk. */
unsigned xiaotai_desk_console_selftest(void);

/* [glue, before xiaotai_framework_start()] Gives the desk a book of four made-up
 * contacts the signalling script calls with: two devices ("dev-kitchen"
 * Kitchen, dial number 8001; "dev-study") and two WeChat users ("wx-alice"
 * Alice; "wx-bob"), read from a list in the service's format. */
xiaotai_err_t xiaotai_desk_console_contacts(void);

/* A send function for xiaotai_bridge_config_t (core/bridge): writes
 * "  [发布] <json>" and always succeeds. */
xiaotai_err_t xiaotai_desk_console_publish(const char *json, size_t length, void *ctx);

/* [any task but the owner] Runs the signalling script (online, contacts, a
 * device contact's call accepted and hung up, a WeChat contact's call
 * rejected, an AI caption, a refused frame, the counters) like
 * xiaotai_desk_console_selftest(). Needs the bridge module with
 * xiaotai_desk_console_publish and xiaotai_desk_console_contacts(); start
 * from the desk as the first script leaves it. */
unsigned xiaotai_desk_console_signal_selftest(void);

#ifdef __cplusplus
}
#endif
