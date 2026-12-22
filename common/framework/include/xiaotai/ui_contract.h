// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Shared value catalogue for ① and ②. Only ② owns and changes state.
 * Version 1.0.0. Append IDs only. In structs all enum codes are uint8_t,
 * flags are 0/1 and text is UTF-8, NUL-terminated even when truncated at
 * a character boundary. Empty text means absent. No borrowed storage. */
#define XIAOTAI_UI_CONTRACT_VERSION 1U

typedef enum {
    XIAOTAI_UI_AI_START = 1,
    XIAOTAI_UI_AI_SUBMIT,
    XIAOTAI_UI_AI_STOP,
    XIAOTAI_UI_DIAL,
    XIAOTAI_UI_VIDEO_DIAL,
    XIAOTAI_UI_ANSWER,
    XIAOTAI_UI_REJECT,
    XIAOTAI_UI_HANGUP,
    XIAOTAI_UI_ROOM_JOIN,
    XIAOTAI_UI_ROOM_TALK,
    XIAOTAI_UI_ROOM_LISTEN,
    XIAOTAI_UI_ROOM_LEAVE,
    XIAOTAI_UI_VIEW_OPEN,
    XIAOTAI_UI_VIEW_CLOSE,
    XIAOTAI_UI_SET_OUTPUT,
    XIAOTAI_UI_BIND_CONFIRM,
    XIAOTAI_UI_BIND_RETRY,
    XIAOTAI_UI_BIND_CANCEL
} xiaotai_ui_action_t;

/* DIAL/VIDEO_DIAL select a device index in contacts_generation. SET_OUTPUT
 * supplies percent (0..100) and muted. ROOM_JOIN uses the assignment held
 * by ②. AI_START, ROOM_JOIN, VIEW_OPEN and SET_OUTPUT use generation 0.
 * For an existing call, binding or other session, echo its nonzero
 * generation, never "whichever is current". Zero every unused field. */
typedef struct {
    uint16_t version, size;
    uint8_t action, muted;
    uint16_t value; /* device index or percent */
    uint64_t generation;
} xiaotai_ui_request_t;

typedef enum {
    XIAOTAI_UI_CALL_IDLE = 0,
    XIAOTAI_UI_CALL_RINGING,    /* also while another activity continues */
    XIAOTAI_UI_CALL_DIALING,
    XIAOTAI_UI_CALL_ANSWERING,  /* accepted by owner, awaiting handover */
    XIAOTAI_UI_CALL_CONNECTING,
    XIAOTAI_UI_CALL_TALKING
} xiaotai_ui_call_state_t;

typedef enum {
    XIAOTAI_UI_REASON_NONE = 0,
    XIAOTAI_UI_LOCAL_REJECT,
    XIAOTAI_UI_LOCAL_HANGUP,
    XIAOTAI_UI_PEER_CANCEL,
    XIAOTAI_UI_PEER_REJECT,
    XIAOTAI_UI_PEER_HANGUP,
    XIAOTAI_UI_RING_TIMEOUT,
    XIAOTAI_UI_ANSWER_TIMEOUT,
    XIAOTAI_UI_HANDOVER_FAILED,
    XIAOTAI_UI_CLOUD_FAILED,
    XIAOTAI_UI_MEDIA_FAILED,
    XIAOTAI_UI_BUSY_REJECT
} xiaotai_ui_call_reason_t;

typedef struct {
    uint64_t generation; /* retained with end_reason in IDLE until next call */
    uint32_t talking_s;
    uint32_t busy_rejects; /* count for this primary generation */
    uint8_t state, end_reason;
    uint8_t second_reason; /* NONE or BUSY_REJECT, never ends the first call */
    uint8_t incoming, ringing, video; /* ringing stays set through incoming setup */
    uint8_t previous_released, cloud_connected, media_ready;
    char peer[65]; /* display name */
} xiaotai_ui_call_t;

typedef enum {
    XIAOTAI_UI_UNBOUND = 0,
    XIAOTAI_UI_BIND_WAITING,
    XIAOTAI_UI_BIND_PENDING_CONFIRM,
    XIAOTAI_UI_BIND_SAVING,
    XIAOTAI_UI_BIND_SAVE_FAILED,
    XIAOTAI_UI_BOUND,
    XIAOTAI_UI_BIND_FAILED
} xiaotai_ui_bind_state_t;

typedef enum {
    XIAOTAI_UI_DELIVERY_NOT_SENT = 0,
    XIAOTAI_UI_DELIVERY_UNKNOWN,
    XIAOTAI_UI_DELIVERY_CONFIRMED
} xiaotai_ui_delivery_t;

typedef struct {
    uint64_t generation;
    uint8_t state, delivery;
    char code[17]; /* display only while waiting for a grant */
} xiaotai_ui_binding_t;

typedef enum {
    XIAOTAI_UI_SESSION_IDLE = 0,
    XIAOTAI_UI_SESSION_CONNECTING,
    XIAOTAI_UI_SESSION_ACTIVE,
    XIAOTAI_UI_SESSION_ENDING
} xiaotai_ui_session_state_t;

typedef struct {
    uint64_t generation;
    uint32_t elapsed_s; /* since ACTIVE */
    uint8_t state; /* xiaotai_ui_session_state_t */
} xiaotai_ui_session_t;

typedef struct {
    uint8_t online_known, online;
    char name[65];
} xiaotai_ui_contact_t;

typedef enum {
    XIAOTAI_UI_SETUP_OFF = 0,
    XIAOTAI_UI_SETUP_WAITING,
    XIAOTAI_UI_SETUP_CONNECTING,
    XIAOTAI_UI_SETUP_REJECTED
} xiaotai_ui_setup_state_t;

typedef struct {
    uint16_t version, size;
    uint8_t volume_percent, muted, resident, online;
    uint64_t revision; /* advances on any change, including contact refresh */
    uint64_t actions;  /* bit (UINT64_C(1) << action) if registered and enabled */
    uint64_t contacts_generation; /* nonzero for a loaded book, changes on replacement */
    uint32_t rounds, last_failures; /* resident session diagnostics */
    uint32_t room_up, room_down, room_signal; /* current room counters */
    uint16_t device_count, wechat_count;
    uint16_t room_members;
    uint8_t provisioning; /* xiaotai_ui_setup_state_t */
    uint8_t no_memory, ptt, view_video;
    char setup_name[33];
    char room_code[8];
    char talker[65];
    char ai_text[97], ai_emotion[12];
    xiaotai_ui_session_t ai, room, view;
    xiaotai_ui_call_t call;
    xiaotai_ui_binding_t binding;
} xiaotai_ui_snapshot_t;

/* [any task] Caller initializes version and size to XIAOTAI_UI_CONTRACT_VERSION and
 * sizeof(struct) for post and snapshot. INVALID_ARG for null or malformed
 * values, NOT_SUPPORTED for another version, INVALID_SIZE for wrong size.
 * Read one consistent copy on entry, change or UI switch. No session reset.
 * Contact reads use the same book generation and zero-based device order
 * as dial. NOT_FOUND past the end, INVALID_STATE on a stale generation.
 * Reads return BUSY instead of waiting. Errors leave outputs untouched. */
xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out);
xiaotai_err_t xiaotai_ui_contact(uint64_t generation, uint16_t index, xiaotai_ui_contact_t *out);

/* [any task] One nonblocking copy per user action. OK means queued only.
 * BUSY on contention/full queue, NOT_FOUND if unregistered, INVALID_STATE
 * for disabled or stale targets. Recheck on owner dispatch. Only the local
 * input path may confirm personal approval. Open channels must use the
 * external entry, which returns NOT_ALLOWED for local-only actions
 * (including all binding actions). Never infer origin from payload. */
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request);
xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *request);

#ifdef __cplusplus
}
#endif
