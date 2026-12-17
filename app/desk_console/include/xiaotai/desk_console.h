// SPDX-License-Identifier: MIT
#pragma once
/* Text front end of the desk sample (xiaotai/desk.h): one command per line,
 * ai | speak | ring | answer | reject | hangup | media | video | wait, frame <json> (one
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
 * chain with the sample contacts (xiaotai_desk_console_contacts).
 *
 * Field diagnostics (common/at, xiaotai/at_diag.h): a line that starts with
 * "AT" goes to the read-only diagnostics console once
 * xiaotai_desk_console_diag() configured it; its sources are the desk's live
 * status (AT+STATUS, AT+HAL) and the sample contacts' counts. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/at_diag.h"
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_DESK_CONSOLE_WAIT_MS 2300U
#define XIAOTAI_DESK_CONSOLE_STEPS 20U
#define XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS 11U
#define XIAOTAI_DESK_CONSOLE_ROOM_STEPS 16U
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

/* The business API's loopback self-test (core/cloud, xiaotai_cloud_selftest):
 * the whole flow (binding code, grant, login, profile, contacts into a book,
 * every fault refused) against a local server, with request URLs built from
 * the given bases and nothing sent anywhere. The strings are static; NULL
 * fields take example values. */
typedef struct {
    const char *device_base; /* discovery "device" */
    const char *call_base;   /* discovery "call" */
    const char *fingerprint; /* xiaotai_identity_fingerprint of the station MAC */
    const char *version;     /* XIAOTAI_FIRMWARE_VERSION */
    const char *chip;
    const char *board;
    uint64_t unix_s;
} xiaotai_desk_console_api_t;

/* [glue or the reader task] Sets what the "api" command runs with (copied;
 * the strings must stay). */
void xiaotai_desk_console_api_config(const xiaotai_desk_console_api_t *config);

/* [a worker task] Runs the API self-test once and writes one line:
 *   API 回环：绑定码 <code>（上报 <n> 次）→授权→登录→档案→联系人 <n> 个（设备 <n>，微信 <n>）；
 *   故障 <safe>/<total> 安全拒绝，请求 <n> 拒 <n>
 * (or "API 回环未通过：..." naming the first step that failed). true when
 * every step passed. The "api" console command runs it too. */
bool xiaotai_desk_console_api_selftest(void);

/* [any task but the owner] Runs the intercom script (core/intercom) like
 * xiaotai_desk_console_selftest(): a room cannot start while the AI chat
 * holds the audio; the AI stops, the device joins a room, a member joins,
 * push to talk and a collision, the member talks and a press is refused, a
 * call while in the room becomes a notice and is rejected (the room goes
 * on), a second one is answered (the room gives the audio up) and hung up
 * (the room listens again and hears the member), the screen line, leaving.
 * Start from the desk as the signalling script leaves it (the AI chat
 * holding the audio). Console commands: "room join <name>", "room leave",
 * "room member <id> on|off", "room talk <id> on|off", "ptt", "unptt",
 * "ai stop". */
unsigned xiaotai_desk_console_room_selftest(void);

/* What the read-only diagnostics show. The strings are static. */
typedef struct {
    const char *version; /* the firmware version, XIAOTAI_FIRMWARE_VERSION */
    uint32_t build;      /* XIAOTAI_FIRMWARE_BUILD */
    const char *board;   /* XIAOTAI_BOARD_ID */
    const char *hw_rev;  /* the board's revision */
    uint32_t needs;      /* XIAOTAI_NEED_* the product needs */
    uint32_t present;    /* XIAOTAI_NEED_* the board satisfies */
    /* NULL: the console's own writer (and the self-tests' record). */
    xiaotai_at_diag_write_fn write;
    void *write_ctx;
} xiaotai_desk_console_diag_t;

/* [glue or the reader task] Configures the read-only diagnostics console
 * with the desk's sources:
 *   AT+STATUS  +STATUS: net=up|down|unknown net_gen= ups= downs=
 *                       activity=call|ai|room|none revision=
 *              +STATUS-CALL: state=<call state> gen=<ordinal of the call>
 *              +STATUS-AI: state=<AI chat state> gen=<sentences> paused_by_call=
 *              +STATUS-CONTACTS: count= device= wechat=
 *              +STATUS-INTERCOM: state=<room state> members= talker=0|1
 *                       paused_by_call= rooms=<rooms ended>
 *   AT+HAL     +HAL: needs=0x.. present=0x.. missing=0x..
 *              +HAL-READY: count= parts=<a,b|->
 *              +HAL-FAILED: count= parts=<a,b|->
 * After it, xiaotai_desk_console_run() hands lines starting with "AT" to it
 * (after the business task handled what was queued). The transport of a
 * board feeds its serial bytes with xiaotai_at_diag_feed() itself.
 * XIAOTAI_ERR_INVALID_ARG without config. */
xiaotai_err_t xiaotai_desk_console_diag(const xiaotai_desk_console_diag_t *config);

#ifdef __cplusplus
}
#endif
