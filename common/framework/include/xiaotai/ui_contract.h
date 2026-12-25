// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Shared value catalogue for ① and ②. Only ② owns and changes state.
 * Version 2.0.0 (larger request and snapshot). Append IDs only.
 * In structs all enum codes are uint8_t,
 * flags are 0/1 and text is UTF-8, NUL-terminated even when truncated at
 * a character boundary. Empty text means absent. No borrowed storage. */
#define XIAOTAI_UI_CONTRACT_VERSION 2U
#define XIAOTAI_UI_ROOM_CODE_DIGITS 6U
#define XIAOTAI_UI_ROOM_PASSWORD_DIGITS 4U
#define XIAOTAI_UI_SETUP_ADDRESS_MAX 48U /* includes NUL */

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
    XIAOTAI_UI_BIND_CANCEL,
    XIAOTAI_UI_ROOM_JOIN_INVITE
} xiaotai_ui_action_t;

/* Independent IDs keep existing exhaustive v2 dispatch switches valid. */
enum {
    XIAOTAI_UI_WECHAT_AUDIO_DIAL = 20,
    XIAOTAI_UI_WECHAT_VIDEO_DIAL = 21,
    XIAOTAI_UI_ROOM_SYNC = 22, /* read assignment only, never JOIN or START */
    XIAOTAI_UI_DEVICE_VIDEO_SENDONLY = 23,
    XIAOTAI_UI_DEVICE_VIDEO_SENDRECV = 24,
    XIAOTAI_UI_REPROVISION = 25,       /* [local-only] enter Wi-Fi reprovisioning; external post returns NOT_ALLOWED */
    XIAOTAI_UI_FACTORY_RESET = 26,     /* [local-only] local factory reset / rescue; external post returns NOT_ALLOWED */
    XIAOTAI_UI_ROOM_JOIN_ASSIGNED = 27 /* refresh and join pre-assigned/recent room only; never creates a room */
};

/* ROOM_JOIN_INVITE only, including external console input. Both fields
 * require exactly the stated number of ASCII digits followed by NUL.
 * Preserve leading zeros. Reject malformed input with INVALID_ARG before
 * enqueueing. Never log or echo the password. Wipe copies after use or
 * discard, including the caller's copy after post returns. */
typedef struct {
    char code[XIAOTAI_UI_ROOM_CODE_DIGITS + 1U];
    char password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];
} xiaotai_ui_room_invite_t;

typedef struct {
    char digits[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];
} xiaotai_ui_room_password_t;

/* DIAL/VIDEO_DIAL select a device index in contacts_generation. SET_OUTPUT
 * supplies percent (0..100) and muted. Device video actions use the same
 * index and generation as DIAL. WeChat uses the first WeChat contact in
 * platform order for contacts_generation, or shows authorization guidance
 * if absent. ROOM_SYNC uses generation zero on explicit user entry only.
 * ROOM_JOIN uses the assigned room or creates one if absent (touch UI).
 * ROOM_JOIN_ASSIGNED refreshes and joins only a pre-assigned/recent room and
 * never creates one. ROOM_JOIN_INVITE requires a matching assignment after
 * joining, never falls back to creation. AI_START, room join variants,
 * VIEW_OPEN, SET_OUTPUT, REPROVISION and FACTORY_RESET use generation 0.
 * REPROVISION and FACTORY_RESET are local-only; external post returns
 * NOT_ALLOWED.
 * For an existing call, binding or other session, echo its nonzero
 * generation, never "whichever is current". Zero every unused field. */
typedef struct {
    uint16_t version, size;
    uint8_t action, muted;
    uint16_t value; /* device index or percent */
    uint64_t generation;
    xiaotai_ui_room_invite_t invite;
    uint8_t reserved[4]; /* must be zero, fixed 32-byte layout */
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

typedef struct {
    char text[65]; /* 1..64 bytes plus NUL, never truncate */
} xiaotai_ui_device_id_t;

typedef enum {
    XIAOTAI_UI_SETUP_OFF = 0,
    XIAOTAI_UI_SETUP_WAITING,
    XIAOTAI_UI_SETUP_CONNECTING,
    XIAOTAI_UI_SETUP_REJECTED,
    XIAOTAI_UI_SETUP_SAVING,
    XIAOTAI_UI_SETUP_SAVE_FAILED, /* storage retry pending */
    XIAOTAI_UI_SETUP_DONE         /* saved, restart pending */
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
    char setup_address[XIAOTAI_UI_SETUP_ADDRESS_MAX]; /* display only, no credentials, empty when off */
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
 * Check the version and size prefix before accessing the rest of either struct.
 * Read one consistent copy on entry, change or UI switch. No session reset.
 * Contact reads use the same book generation and zero-based device order
 * as dial. NOT_FOUND past the end, INVALID_STATE on a stale generation.
 * Reads return BUSY instead of waiting. Errors leave outputs untouched. */
xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out);
xiaotai_err_t xiaotai_ui_contact(uint64_t generation, uint16_t index, xiaotai_ui_contact_t *out);

/* [any task] ② resolves an exact case-sensitive ID in the device list only.
 * Use snapshot.contacts_generation as book_generation. On OK pass that
 * same generation and zero-based index to contact or DIAL/VIDEO_DIAL.
 * INVALID_ARG on null, zero generation, empty or unterminated ID. A stale
 * book gives INVALID_STATE, no device match gives NOT_FOUND. No retained
 * pointers. BUSY on contention. Errors leave the index untouched. */
xiaotai_err_t xiaotai_ui_find_device(uint64_t book_generation, const xiaotai_ui_device_id_t *id,
                                     uint16_t *out_index);

typedef enum {
    XIAOTAI_UI_WECHAT_NO_GUIDE = 0,
    XIAOTAI_UI_WECHAT_SHOW_MINI_PROGRAM,
    XIAOTAI_UI_WECHAT_PROMPT_SCAN_DEVICE
} xiaotai_ui_wechat_guide_t;

typedef struct {
    uint8_t guide; /* xiaotai_ui_wechat_guide_t */
} xiaotai_ui_wechat_view_t;

typedef struct {
    /* H264=1, MJPEG=2. Bit (1u << mode) per direction and bit
     * (2 * (up - 1) + down - 1) per concurrent pair. */
    uint8_t up_mask, down_mask, duplex_mask;
    uint8_t up_video, down_video; /* active local modes, zero when off */
} xiaotai_ui_video_view_t;

typedef struct {
    char name[65];
    uint8_t speaking; /* independent for each member */
} xiaotai_ui_room_member_t;

/* [any task] Thread-safe read-only copies at exactly snapshot.revision.
 * View changes advance that revision. No I/O, tokens, keys or credentials.
 * Read indices 0..room_members-1 at one revision. INVALID_ARG on NULL,
 * INVALID_STATE on stale revision, NOT_FOUND past the end, BUSY on
 * contention. Errors leave outputs untouched. */
xiaotai_err_t xiaotai_ui_wechat_view(uint64_t revision, xiaotai_ui_wechat_view_t *out);
xiaotai_err_t xiaotai_ui_video_view(uint64_t revision, xiaotai_ui_video_view_t *out);
xiaotai_err_t xiaotai_ui_room_member(uint64_t revision, uint16_t index, xiaotai_ui_room_member_t *out);

/* [trusted local display only] Copy the four digits and NUL only for an
 * active room created here. Never publish in the general snapshot, expose
 * to external commands or return an invite password. Wipe after display.
 * INVALID_ARG on null or zero generation, INVALID_STATE on stale/inactive,
 * NOT_FOUND if not created here, NOT_ALLOWED for external callers, BUSY
 * on contention. Clear the entire non-null output on failure. */
xiaotai_err_t xiaotai_ui_room_password_local(uint64_t room_generation, xiaotai_ui_room_password_t *out);

/* [any task] One nonblocking copy per user action. OK means queued only.
 * BUSY on contention/full queue, NOT_FOUND if unregistered, INVALID_STATE
 * for disabled or stale targets. Recheck on owner dispatch. Only the local
 * input path may confirm personal approval or trigger local reprovisioning /
 * factory reset. Open channels must use the external entry, which returns
 * NOT_ALLOWED for local-only actions (including all binding actions,
 * REPROVISION and FACTORY_RESET). Never infer origin from payload. */
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request);
xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *request);

#ifdef __cplusplus
}
#endif
