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

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_DESK_EVENT_PART "desk.part"
#define XIAOTAI_DESK_EVENT_KEY "desk.key"
#define XIAOTAI_DESK_EVENT_TOUCH "desk.touch"
#define XIAOTAI_DESK_EVENT_BOARD "desk.board"

typedef enum {
    XIAOTAI_DESK_PART_UNKNOWN = 0, /* not reported yet */
    XIAOTAI_DESK_PART_READY,
    XIAOTAI_DESK_PART_FAILED,
    XIAOTAI_DESK_PART_ABSENT,      /* the board has none */
} xiaotai_desk_part_state_t;

typedef enum {
    XIAOTAI_DESK_DISPLAY = 0,
    XIAOTAI_DESK_AUDIO,
    XIAOTAI_DESK_CAMERA,
    XIAOTAI_DESK_KEY,
    XIAOTAI_DESK_TOUCH,
    XIAOTAI_DESK_PARTS,
} xiaotai_desk_part_t;

#define XIAOTAI_DESK_BOARD_MAX 24U
#define XIAOTAI_DESK_EMOTION_MAX 12U
#define XIAOTAI_DESK_SUBTITLE_MAX 34U /* fits the subtitle line after "SAYS " */
#define XIAOTAI_DESK_TALKER_MAX 13U   /* fits the room line after "ROOM RX " */
#define XIAOTAI_DESK_AI_TEXT_MAX 97U  /* the last sentence in UTF-8, whole characters, with the terminator */

typedef struct {
    uint32_t revision;                 /* advances with every change; 0 before the desk started */
    char board[XIAOTAI_DESK_BOARD_MAX]; /* "" until reported */
    uint8_t parts[XIAOTAI_DESK_PARTS]; /* xiaotai_desk_part_state_t */
    bool network_known;                /* a net event arrived */
    bool network_up;
    int32_t network_generation;        /* of the current or last address */
    uint32_t network_ups, network_downs;
    uint32_t key_presses;
    uint32_t touches;
    int32_t touch_x, touch_y;          /* of the last touch; -1 before the first */
    uint8_t call;                      /* xiaotai_call_state_t of the call module (xiaotai/call.h) */
    uint32_t calls_ended;
    uint8_t ai;                        /* xiaotai_ai_chat_state_t of the AI chat (xiaotai/ai_chat.h) */
    bool ai_paused_by_call;            /* paused because a call took the audio */
    uint32_t ai_sentences;
    char ai_emotion[XIAOTAI_DESK_EMOTION_MAX];  /* "" before the first */
    char ai_subtitle[XIAOTAI_DESK_SUBTITLE_MAX]; /* the last sentence in ASCII ('?' for each other character) */
    char ai_text[XIAOTAI_DESK_AI_TEXT_MAX];      /* the same sentence as sent (UTF-8), cut at a character */
    uint8_t intercom;                  /* xiaotai_intercom_state_t of the room (xiaotai/intercom.h) */
    uint8_t intercom_members;          /* other members in the room */
    bool intercom_by_call;             /* suspended because a call took the audio */
    char intercom_talker[XIAOTAI_DESK_TALKER_MAX]; /* the member who talks in ASCII, "" when none */
    uint32_t intercom_rooms;           /* rooms ended */
} xiaotai_desk_status_t;

/* [owner] After each change, with the new snapshot. */
typedef void (*xiaotai_desk_status_fn)(const xiaotai_desk_status_t *status, void *ctx);

/* [glue] Before xiaotai_framework_start(); NULL removes it. */
void xiaotai_desk_status_watch(xiaotai_desk_status_fn watcher, void *ctx);

/* [any] Copies the current snapshot. */
void xiaotai_desk_status_get(xiaotai_desk_status_t *out);

/* Name of a part as the events and the lines use it; NULL when out of range. */
const char *xiaotai_desk_part_name(xiaotai_desk_part_t part);

/* [any] Emit the events above. */
xiaotai_err_t xiaotai_desk_report_part(xiaotai_desk_part_t part, xiaotai_desk_part_state_t state);
xiaotai_err_t xiaotai_desk_report_key(const char *role);
xiaotai_err_t xiaotai_desk_report_touch(uint16_t x, uint16_t y);
xiaotai_err_t xiaotai_desk_report_board(const char *name);

/* ------------------------------------------------------------------ lines */

#define XIAOTAI_DESK_STATUS_LINES 9U
#define XIAOTAI_DESK_STATUS_LINE_MAX 40U /* characters with the terminator */

typedef enum {
    XIAOTAI_DESK_TONE_TITLE = 0,
    XIAOTAI_DESK_TONE_PLAIN,
    XIAOTAI_DESK_TONE_GOOD,
    XIAOTAI_DESK_TONE_BAD,
    XIAOTAI_DESK_TONE_QUIET,
} xiaotai_desk_tone_t;

typedef struct {
    char text[XIAOTAI_DESK_STATUS_LINE_MAX];
    uint8_t tone; /* xiaotai_desk_tone_t */
} xiaotai_desk_status_line_t;

/* Fills XIAOTAI_DESK_STATUS_LINES lines, upper-case ASCII, the first one the
 * title. A line's text and tone depend on the snapshot only, so two snapshots
 * whose line i is equal draw line i the same. */
void xiaotai_desk_status_lines(const xiaotai_desk_status_t *status,
                               xiaotai_desk_status_line_t lines[XIAOTAI_DESK_STATUS_LINES]);

#ifdef __cplusplus
}
#endif
