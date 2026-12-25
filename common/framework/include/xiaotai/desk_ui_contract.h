// SPDX-License-Identifier: MIT
#pragma once
/* What the desk sample's front ends (① app/desk_console, app/status_panel) may
 * use of the desk business (②), next to ui_contract.h, which serves the live
 * products. ② owns and changes every value and defines every function here;
 * ① reads copies and never includes a header of ②.
 *
 * Commands stay the registered intents "desk.*" (xiaotai/framework.h). This
 * header adds what an intent cannot carry: read-only snapshots, reported
 * inputs, and requests whose result comes back to the caller.
 *
 * Task tags follow xiaotai/framework.h ([glue], [any], [worker]). No borrowed
 * storage: snapshots are copies, names are static strings. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Desk sample contract 1.0.0. Only incompatible changes advance the major. */
#define XIAOTAI_DESK_UI_CONTRACT_VERSION 1U
#define XIAOTAI_DESK_UI_CONTRACT_MINOR 0U
#define XIAOTAI_DESK_UI_CONTRACT_PATCH 0U

/* -------------------------------------------------------- status snapshot */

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

/* call, ai and intercom are state codes of ②: 0 is idle, any other value is
 * only for xiaotai_desk_ui_names(). */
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
    uint8_t call;
    uint32_t calls_ended;
    uint8_t ai;
    bool ai_paused_by_call;            /* paused because a call took the audio */
    uint32_t ai_sentences;
    char ai_emotion[XIAOTAI_DESK_EMOTION_MAX];  /* "" before the first */
    char ai_subtitle[XIAOTAI_DESK_SUBTITLE_MAX]; /* the last sentence in ASCII ('?' for each other character) */
    char ai_text[XIAOTAI_DESK_AI_TEXT_MAX];      /* the same sentence as sent (UTF-8), cut at a character */
    uint8_t intercom;
    uint8_t intercom_members;          /* other members in the room */
    bool intercom_by_call;             /* suspended because a call took the audio */
    char intercom_talker[XIAOTAI_DESK_TALKER_MAX]; /* the member who talks in ASCII, "" when none */
    uint32_t intercom_rooms;           /* rooms ended */
} xiaotai_desk_status_t;

/* [any] Copies the current snapshot; all zero (touch -1) before the desk
 * started. NULL is ignored. */
void xiaotai_desk_status_get(xiaotai_desk_status_t *out);

/* Name of a part as the events and the lines use it; NULL when out of range. */
const char *xiaotai_desk_part_name(xiaotai_desk_part_t part);

/* The words for a snapshot's state codes, never NULL. activity names who
 * holds the audio: "call", "ai", "room" or "none". */
typedef struct {
    const char *activity;
    const char *call;
    const char *ai;
    const char *intercom;
} xiaotai_desk_ui_names_t;

/* [any] Depends on the snapshot only. A NULL status reads as an idle desk;
 * a NULL out is ignored. */
void xiaotai_desk_ui_names(const xiaotai_desk_status_t *status, xiaotai_desk_ui_names_t *out);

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
 * whose line i is equal draw line i the same. A NULL status reads as a desk
 * that has not started; lines is required, with room for all of them. */
void xiaotai_desk_status_lines(const xiaotai_desk_status_t *status,
                               xiaotai_desk_status_line_t lines[XIAOTAI_DESK_STATUS_LINES]);

/* ----------------------------------------------------------------- inputs */

/* [any] One key press (role: the key's role) and one touch. Queued for the
 * business task; the framework's error when its queue is full. */
xiaotai_err_t xiaotai_desk_report_key(const char *role);
xiaotai_err_t xiaotai_desk_report_touch(uint16_t x, uint16_t y);

/* [any] One protocol frame for the desk, as it came (JSON, length bytes):
 * parsed here, applied on the business task. A refused frame changes nothing:
 * XIAOTAI_ERR_INVALID_SIZE too long, XIAOTAI_ERR_NOT_SUPPORTED an unknown
 * type, XIAOTAI_ERR_INVALID_ARG a malformed frame or field, or the
 * framework's error when its queue is full. */
xiaotai_err_t xiaotai_desk_frame(const char *text, size_t length);

/* ------------------------------------------------------- signalling bridge */

/* Events the signalling bridge follows, emitted as the presence connection
 * does: FRAME with the frame's text as data, CHANGED with args.value 1 for
 * online and 0 for offline. ① emits them only in the desk sample, to inject
 * loopback frames inside the process; a live product leaves them to ④a. */
#define XIAOTAI_BRIDGE_EVENT_FRAME "presence.frame"
#define XIAOTAI_BRIDGE_EVENT_CHANGED "presence.changed"

typedef struct {
    uint32_t frames_in;      /* frames handed to the desk */
    uint32_t frames_refused; /* frames the protocol layer refused, or the queue */
    uint32_t frames_out;     /* replies and profiles sent */
    uint32_t profiles;       /* of which, device profiles */
    uint32_t send_failures;
} xiaotai_bridge_stats_t;

/* [any] Counters since the last configuration. NULL is ignored. */
void xiaotai_bridge_stats(xiaotai_bridge_stats_t *stats);

/* ------------------------------------------------------- sample and checks */

typedef struct {
    uint16_t total, device, wechat;
} xiaotai_desk_ui_contacts_t;

/* [glue, before xiaotai_framework_start()] Installs the sample's contacts
 * (two devices and two WeChat users). The desk owns the book. On success,
 * out (optional) receives the counts. Creation, load and registration
 * errors propagate unchanged and leave out untouched. */
xiaotai_err_t xiaotai_desk_ui_sample_contacts(xiaotai_desk_ui_contacts_t *out);

/* The strings are read during the call only and never cut: one too long for
 * the service counts as empty. A NULL device_base selects the sample default;
 * an empty one fails the binding stage, an empty call_base the contacts stage,
 * and a NULL or empty version, chip or board the profile stage. */
typedef struct {
    const char *device_base; /* discovery "device" */
    const char *call_base;   /* discovery "call"; NULL: the device's */
    const char *version;
    const char *chip;
    const char *board;
} xiaotai_desk_ui_api_config_t;

typedef struct {
    uint32_t demo_code; /* a fixed example, never usable for binding; 0: not reached */
    uint8_t bind_reports;
    bool granted, logged_in, profiled;
    uint16_t contacts, devices, wechat;
    uint8_t faults_safe, faults_total;
    uint32_t requests, refused;
} xiaotai_desk_ui_api_report_t;

/* [worker, one at a time] The business API's loopback self-test: binding,
 * grant, login, profile, contacts and injected faults against a local server.
 * Blocks until done; no network, no live identity or session. One at a time is
 * the caller's duty: a second concurrent call is not detected, no
 * XIAOTAI_ERR_BUSY comes back.
 * XIAOTAI_OK: every stage passed. XIAOTAI_FAIL: out holds the stages reached,
 * the others are zero. XIAOTAI_ERR_NO_MEM: no workspace, out is all zero.
 * XIAOTAI_ERR_INVALID_ARG: config or out is NULL, out is left untouched. */
xiaotai_err_t xiaotai_desk_ui_api_selftest(const xiaotai_desk_ui_api_config_t *config,
                                           xiaotai_desk_ui_api_report_t *out);

#ifdef __cplusplus
}
#endif
