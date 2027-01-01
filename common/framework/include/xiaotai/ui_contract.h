// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Shared value catalogue for ① and ②. Only ② owns and changes state.
 * Version 3.0.0 (companion UI actions, bounded hot snapshot and revision-gated
 * on-demand read-only subviews). Append IDs only.
 * In structs all enum codes are uint8_t,
 * flags are 0/1 and text is UTF-8, NUL-terminated even when truncated at
 * a character boundary. Empty text means absent. No borrowed storage. */
#define XIAOTAI_UI_CONTRACT_VERSION 3U
#define XIAOTAI_UI_ROOM_CODE_DIGITS 6U
#define XIAOTAI_UI_ROOM_PASSWORD_DIGITS 4U
#define XIAOTAI_UI_SETUP_ADDRESS_MAX 48U /* includes NUL */
#define XIAOTAI_UI_SIGNAL_DISCONNECTED 0xFFU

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
    XIAOTAI_UI_ROOM_JOIN_ASSIGNED = 27, /* refresh and join pre-assigned/recent room only; never creates a room */
    XIAOTAI_UI_ROOM_CREATE_OPEN = 28,      /* create open (passwordless) room (touch UI only) */
    XIAOTAI_UI_ROOM_CREATE_PROTECTED = 29, /* create 4-digit password room (touch UI only) */
    XIAOTAI_UI_ROOM_DISCONNECT = 30,       /* disconnect local room media without cancelling platform assignment */
    XIAOTAI_UI_CALL_MIC_TOGGLE = 31,       /* toggle active call microphone mute */
    XIAOTAI_UI_CALL_CAMERA_TOGGLE = 32,    /* toggle active video call local camera */
    XIAOTAI_UI_CALL_VIDEO_ROTATE = 33,     /* rotate active call received video 90 degrees clockwise */
    XIAOTAI_UI_BIND_REPLAY_CODE = 34,      /* [local-only] replay current binding verification code audio */
    XIAOTAI_UI_SETTING_SET = 35,           /* update one setting: muted=xiaotai_ui_setting_key_t, value=setting value */
    XIAOTAI_UI_CONTACTS_REFRESH = 36,      /* explicitly trigger asynchronous contacts refresh */
    XIAOTAI_UI_VIEW_TALKBACK_STOP = 37,    /* local privacy cut-off for active remote view / talkback */
    XIAOTAI_UI_OTA_CHECK = 38,             /* [local-only] manual check */
    XIAOTAI_UI_OTA_CONFIRM_INSTALL = 39,   /* [local-only] explicit consent for the displayed candidate */
    XIAOTAI_UI_OTA_CANCEL = 40,            /* [local-only] download only */
    XIAOTAI_UI_OTA_RECHECK = 41,           /* [local-only] fresh query after failure */

    /* Optional v3 controls. Check the action bit and, for SOUND_CONTROL,
     * sound_view.controls. All unspecified request fields must be zero.
     * As for AI_STOP, AI_INTERRUPT is available via post_external. The
     * remaining controls below require trusted local input (NOT_ALLOWED
     * on post_external). Recheck permission and identity on dispatch. */
    XIAOTAI_UI_AI_INTERRUPT = 42,   /* active ai.generation, keep the session */
    XIAOTAI_UI_NETWORK_RETRY = 43,  /* retry, never forget or replace a profile */
    XIAOTAI_UI_WIFI_SCAN = 44,
    XIAOTAI_UI_WIFI_PROFILE = 45,   /* only via post_wifi_local */
    XIAOTAI_UI_SOUND_CONTROL = 46,  /* muted = subcommand in the sound view section */
    XIAOTAI_UI_OBSERVE = 47,        /* value 1 start locally, 0 stop and disarm */
    XIAOTAI_UI_ALERT_ARM = 48,      /* contacts_generation and zero-based contact index in value */
    XIAOTAI_UI_ALERT_DISARM = 49    /* cancel pending alert, even when offline */
};

/* ALERT_ARM requires explicit local confirmation, an authorized binding
 * and a routable WeChat contact. Use the same snapshot.contacts_generation
 * and index space as WECHAT_AUDIO_DIAL. This generation advances monotonically
 * and is never reused across reconnect or rebind. Never accept a subview
 * revision as a routing token. Invalidate selection and pending alert on
 * book replacement, binding or authorization loss. Recheck the original
 * identity before sending. A stale target returns INVALID_STATE. */

/* ROOM_JOIN_INVITE and ROOM_CREATE_PROTECTED payload, including external
 * console input for ROOM_JOIN_INVITE.
 * - ROOM_JOIN_INVITE: code requires exactly XIAOTAI_UI_ROOM_CODE_DIGITS (6)
 *   ASCII digits followed by NUL; password is either empty (all zero bytes)
 *   for an open/passwordless room, or exactly XIAOTAI_UI_ROOM_PASSWORD_DIGITS
 *   (4) ASCII digits followed by NUL (1..3 digits are malformed).
 * - ROOM_CREATE_PROTECTED: code must be all zero bytes; password is either
 *   empty (② generates a 4-digit password) or exactly 4 ASCII digits + NUL.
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
 * index and generation as DIAL.
 * WECHAT_AUDIO_DIAL/WECHAT_VIDEO_DIAL use contacts_generation and select a
 * zero-based WeChat contact index in platform order via value (0 selects the
 * first WeChat contact; 0..wechat_count-1 matches xiaotai_ui_wechat_contact()).
 * When wechat_count is 0, value 0 shows authorization guidance.
 * ROOM_SYNC uses generation zero on explicit user entry only.
 * ROOM_JOIN uses the assigned room or creates one if absent (touch UI).
 * ROOM_JOIN_ASSIGNED refreshes and joins only a pre-assigned/recent room and
 * never creates one. ROOM_JOIN_INVITE requires a matching assignment after
 * joining, never falls back to creation; empty invite.password joins an open
 * room, 4 ASCII digits joins a password-protected room.
 * ROOM_CREATE_OPEN and ROOM_CREATE_PROTECTED create a new room (touch UI only)
 * with generation 0; ROOM_DISCONNECT echoes nonzero room.generation and ends
 * local room media while preserving platform assignment.
 * CALL_MIC_TOGGLE, CALL_CAMERA_TOGGLE and CALL_VIDEO_ROTATE echo nonzero
 * call.generation with muted 0, value 0 and zero invite.
 * VIEW_TALKBACK_STOP echoes nonzero view.generation with muted 0, value 0.
 * SETTING_SET uses generation 0, muted = nonzero xiaotai_ui_setting_key_t,
 * value = bounded setting value, and zero invite.
 * AI_START, room join/create variants, VIEW_OPEN, SET_OUTPUT, SETTING_SET,
 * CONTACTS_REFRESH, REPROVISION and FACTORY_RESET use generation 0.
 * All OTA actions echo the nonzero generation of the displayed OTA snapshot
 * (not revision); muted, value, invite and reserved must all be zero.
 * All binding actions (including BIND_REPLAY_CODE), REPROVISION, FACTORY_RESET
 * and all OTA actions are local-only; external post returns NOT_ALLOWED.
 * For an existing call, binding or other session, echo its nonzero
 * generation, never "whichever is current". Zero every unused field. */
typedef struct {
    uint16_t version, size;
    uint8_t action, muted;
    uint16_t value; /* contact index, percent, or setting value */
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
    XIAOTAI_UI_BUSY_REJECT,
    XIAOTAI_UI_VIDEO_UNAVAILABLE
} xiaotai_ui_call_reason_t;

/* Local perspective. Only SENDONLY, SENDRECV and RECVONLY authorize a
 * video option. NONE and unknown values never do. The owner intersects
 * local and peer codecs per direction and rechecks on VIDEO_DIAL and
 * WECHAT_VIDEO_DIAL. If no direction matches, the business owner applies
 * product policy to decide whether to place a separate voice call.
 * A legacy video flag alone proves neither direction nor permission. */
typedef enum {
    XIAOTAI_UI_CALL_VIDEO_NONE = 0,
    XIAOTAI_UI_CALL_VIDEO_SENDONLY,
    XIAOTAI_UI_CALL_VIDEO_SENDRECV,
    XIAOTAI_UI_CALL_VIDEO_RECVONLY
} xiaotai_ui_call_video_dir_t;

typedef struct {
    uint64_t generation; /* retained with end_reason in IDLE until next call */
    uint32_t talking_s;
    uint32_t busy_rejects; /* count for this primary generation */
    uint8_t state, end_reason;
    uint8_t second_reason; /* NONE or BUSY_REJECT, never ends the first call */
    uint8_t incoming, ringing, video; /* ringing stays set through incoming setup */
    uint8_t previous_released, cloud_connected, media_ready;
    char peer[65]; /* display name */
    /* Per invitation/session, including secondary ringing calls. Unlike
     * snapshot.call_video_dir (active streams), retained during camera mute.
     * video set with NONE/unknown means unresolved video, not a voice call. */
    uint8_t video_dir; /* xiaotai_ui_call_video_dir_t, in existing tail padding */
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
    XIAOTAI_UI_BIND_REASON_NONE = 0,
    XIAOTAI_UI_BIND_REASON_IDENTITY_MISMATCH,
    XIAOTAI_UI_BIND_REASON_MALFORMED_GRANT,
    XIAOTAI_UI_BIND_REASON_SUBSCRIPTION_REJECTED,
    XIAOTAI_UI_BIND_REASON_EXPIRED,
    XIAOTAI_UI_BIND_REASON_NETWORK,
    XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND = 6
} xiaotai_ui_bind_reason_t;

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

typedef enum {
    XIAOTAI_UI_AI_IDLE = 0,
    XIAOTAI_UI_AI_LISTENING,
    XIAOTAI_UI_AI_THINKING,
    XIAOTAI_UI_AI_SPEAKING
} xiaotai_ui_ai_phase_t;

typedef enum {
    XIAOTAI_UI_AI_START_ERROR_NONE = 0,      /* no failure or cleared */
    XIAOTAI_UI_AI_START_ERROR_NO_MEMORY = 1, /* task stack or buffer allocation failed */
    XIAOTAI_UI_AI_START_ERROR_CONNECT = 2,   /* online, but service or signaling connection failed */
    XIAOTAI_UI_AI_START_ERROR_TIMEOUT = 3,   /* startup or connection timed out */
    XIAOTAI_UI_AI_START_ERROR_MEDIA = 4,     /* capture/playback device or media pipeline init failed */
    XIAOTAI_UI_AI_START_ERROR_RESOURCE = 5,  /* call, higher-priority session or concurrent use blocks access */
    XIAOTAI_UI_AI_START_ERROR_OTHER = 6,
    XIAOTAI_UI_AI_START_ERROR_OFFLINE = 7    /* no network connectivity */
} xiaotai_ui_ai_start_error_t;

typedef enum {
    XIAOTAI_UI_SPEAKER_NONE = 0,
    XIAOTAI_UI_SPEAKER_ASSISTANT,
    XIAOTAI_UI_SPEAKER_USER
} xiaotai_ui_speaker_t;

typedef enum {
    XIAOTAI_UI_ROOM_ERR_NONE = 0,
    XIAOTAI_UI_ROOM_ERR_NOT_FOUND,
    XIAOTAI_UI_ROOM_ERR_WRONG_PASSWORD,
    XIAOTAI_UI_ROOM_ERR_LOCKED,
    XIAOTAI_UI_ROOM_ERR_FULL,
    XIAOTAI_UI_ROOM_ERR_NETWORK,
    XIAOTAI_UI_ROOM_ERR_CLOSED
} xiaotai_ui_room_error_t;

typedef struct {
    uint64_t generation;
    uint32_t elapsed_s; /* since ACTIVE */
    uint8_t state; /* xiaotai_ui_session_state_t */
} xiaotai_ui_session_t;

typedef struct {
    uint8_t online_known, online;
    char name[65];
    uint8_t video_dir; /* available xiaotai_ui_call_video_dir_t for this book generation */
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

    /* v3 tail extension (+80 B, bounded within +104 B SRAM/stack budget).
     * Zero-initialized callers remain valid without changing earlier offsets. */
    uint64_t settings_revision;        /* nonzero when settings subview is readable */
    uint64_t network_revision;         /* nonzero when network subview is readable */
    uint64_t diag_revision;            /* nonzero when diagnostics subview is readable */
    uint64_t wechat_contacts_revision; /* nonzero when WeChat contacts subview is readable */
    uint64_t recent_calls_revision;    /* nonzero when recent calls subview is readable */
    uint32_t bind_remaining_s;         /* remaining binding code seconds; 0 if unknown/expired */
    uint32_t ai_caption_duration_ms;   /* estimated spoken duration of ai_text in ms; 0 unknown */
    uint32_t ai_caption_seq;           /* monotonic sequence for streaming caption updates */
    uint16_t recent_calls_count;       /* readable entries in xiaotai_ui_recent_call() */
    uint16_t bind_total_s;             /* server validity window in seconds; 0 unknown */
    uint8_t bind_expiry_known;         /* 0/1: 1 when bind_remaining_s comes from server exp */
    uint8_t bind_reason;               /* xiaotai_ui_bind_reason_t, see UNBOUND below */
    uint8_t call_mic_muted;            /* 0/1: active call microphone muted */
    uint8_t call_camera_off;           /* 0/1: active video call local camera off */
    uint8_t call_video_rotation;       /* 0..3 clockwise 90-degree steps */
    uint8_t call_video_dir;            /* xiaotai_ui_call_video_dir_t */
    uint8_t call_is_wechat;            /* 0=device call, 1=WeChat call */
    uint8_t ai_phase;                  /* xiaotai_ui_ai_phase_t */
    uint8_t ai_speaker;                /* xiaotai_ui_speaker_t of ai_text */
    uint8_t ai_level;                  /* voice activity 0..3 */
    uint8_t ai_vision_active;          /* 0/1: AI vision active in session */
    uint8_t room_has_password;         /* 0/1: current room has a 4-digit password */
    uint8_t room_created_locally;      /* 0/1: current room created on this device */
    uint8_t room_error;                /* xiaotai_ui_room_error_t */
    uint8_t view_talkback;             /* 0/1: H5 remote two-way talkback active */
    uint8_t mic_muted;                 /* 0/1: global microphone mute state */
    uint8_t wifi_signal_bars;          /* 0..3 bars, or XIAOTAI_UI_SIGNAL_DISCONNECTED */
    uint8_t time_synced;               /* 0/1: wall clock synchronized */
    uint8_t home_emotion_index;        /* 0..22: selected idle home expression index */
    /* Every AI start attempt (key, touch, voice, remote or other trigger)
     * clears ai_start_error to XIAOTAI_UI_AI_START_ERROR_NONE without resetting
     * ai_start_error_seq. For each synchronous or asynchronous failure before
     * XIAOTAI_UI_SESSION_ACTIVE, publish the reason and increment the sequence
     * once (initially 0, wrap 255 to 1). Both publishing and clearing an error
     * must advance snapshot.revision. Cancellation and normal exit are not failures.
     *
     * A non-NONE reason with ai_start_error_seq != last_seen_seq is a new failure.
     * On mount or view switch, the UI may seed last_seen_seq from the current
     * sequence to skip replay, or consume the current error. Product/UI policy
     * decides whether and how to provide feedback. */
    uint8_t ai_start_error;            /* xiaotai_ui_ai_start_error_t */
    uint8_t ai_start_error_seq;
    uint8_t reserved_v3[2];            /* must be zero */
    uint8_t net_fault;                 /* xiaotai_live_net_fault_t (live_types.h), 0 unless bring-up is blocked */
} xiaotai_ui_snapshot_t;

/* On entry to UNBOUND, dismiss all confirmations and reset secondary pages
 * and QR selection. For remote unbinding, ② publishes REMOTE_UNBIND with
 * an empty code and zero countdown, then clears the reason on leaving this
 * transition. Show “设备已解绑，正在获取绑定码” immediately, even with
 * generation zero or a retry action. Reserve “已取消绑定” for local cancel.
 * Headless devices may announce the transition before code playback. */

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

/* Optional local detail selection. Only link these readers with a provider.
 * ② assigns a nonzero opaque ID unique to a contact in its binding and
 * channel. It survives renames, reordering and book replacement. Never
 * reassign it to another contact or embed phone numbers, external IDs or
 * credentials. An all-zero ID is invalid. Compare only within that binding and
 * channel. Discard on unbind or authorization loss. Never log, persist,
 * export or use as a dialing or authorization token. */
enum { XIAOTAI_UI_CONTACT_DEVICE = 0, XIAOTAI_UI_CONTACT_WECHAT = 1 };
typedef struct {
    uint8_t opaque[16];
} xiaotai_ui_contact_id_t;

/* [any task] Nonblocking read-only copies, no I/O or retained pointers.
 * Both use snapshot.contacts_generation and zero-based per-channel indexes.
 * XIAOTAI_OK means contact_id copied the selected row's ID or find_contact
 * returned its current index in the same channel. Reread details from
 * that snapshot using contacts_generation for devices and
 * wechat_contacts_revision for WeChat. Never fall back to a name or old index.
 *
 * XIAOTAI_ERR_INVALID_ARG for null pointers, zero generation, unknown or mismatched channel,
 * out-of-range input index in the current book or an all-zero ID.
 * XIAOTAI_ERR_BUSY on contention, XIAOTAI_ERR_INVALID_STATE for a stale
 * generation, incomplete book or expired binding. While still bound, keep
 * the detail open on either error and retry from a fresh snapshot next tick.
 * Only find_contact may return XIAOTAI_ERR_NOT_FOUND, solely for confirmed
 * absence in the current complete book for that binding and channel. Only
 * then dismiss the detail with “联系人已移除，请重新选择”.
 * Errors leave outputs untouched. */
xiaotai_err_t xiaotai_ui_contact_id(uint64_t generation, uint8_t channel, uint16_t index,
                                   xiaotai_ui_contact_id_t *out);
xiaotai_err_t xiaotai_ui_find_contact(uint64_t generation, uint8_t channel,
                                     const xiaotai_ui_contact_id_t *id, uint16_t *out_index);

/* Independent main firmware snapshot for enabled dual-slot display products.
 * The hot snapshot leaves OTA action bits clear. */
#define XIAOTAI_UI_OTA_SNAPSHOT_VERSION 1U

typedef enum {
    XIAOTAI_UI_OTA_IDLE = 0,
    XIAOTAI_UI_OTA_CHECKING,
    XIAOTAI_UI_OTA_NO_UPDATE,
    XIAOTAI_UI_OTA_AVAILABLE,
    XIAOTAI_UI_OTA_PREPARING,
    XIAOTAI_UI_OTA_DOWNLOADING,
    XIAOTAI_UI_OTA_VERIFYING,
    XIAOTAI_UI_OTA_COMMITTING,
    XIAOTAI_UI_OTA_WAIT_REBOOT,
    XIAOTAI_UI_OTA_TRIAL,
    XIAOTAI_UI_OTA_CONFIRMED, /* only success indication, after boot confirmation */
    XIAOTAI_UI_OTA_CANCELLED,
    XIAOTAI_UI_OTA_FAILED
} xiaotai_ui_ota_stage_t;

typedef enum {
    XIAOTAI_UI_OTA_FAILURE_NONE = 0,
    XIAOTAI_UI_OTA_FAILURE_BUSY,
    XIAOTAI_UI_OTA_FAILURE_OFFLINE,
    XIAOTAI_UI_OTA_FAILURE_MISMATCH,
    XIAOTAI_UI_OTA_FAILURE_TIMEOUT,
    XIAOTAI_UI_OTA_FAILURE_TRANSFER,
    XIAOTAI_UI_OTA_FAILURE_WRITE,
    XIAOTAI_UI_OTA_FAILURE_VERIFY,
    XIAOTAI_UI_OTA_FAILURE_COMMIT,
    XIAOTAI_UI_OTA_FAILURE_REBOOT,
    XIAOTAI_UI_OTA_FAILURE_ROLLBACK
} xiaotai_ui_ota_failure_t;

/* Display values only. Never expose addresses, identities, credentials,
 * signatures, candidate references or digests, even in version strings.
 * Copy complete versions without truncation; absent candidate = empty/zero. */
typedef struct {
    uint16_t version, size; /* OTA_SNAPSHOT_VERSION, sizeof(xiaotai_ui_ota_snapshot_t) */
    uint8_t stage;          /* xiaotai_ui_ota_stage_t */
    uint8_t failure;        /* xiaotai_ui_ota_failure_t; non-NONE iff FAILED */
    uint8_t progress_percent; /* 0..100 during download, zero otherwise; never success */
    uint8_t reserved;       /* zero */
    uint64_t revision;      /* nonzero, advances on every visible change */
    uint64_t actions;       /* enabled OTA bits only: UINT64_C(1) << action */
    uint64_t generation;    /* nonzero, independent of progress revisions */
    uint32_t current_build_number, candidate_build_number;
    char current_version[24], candidate_version[24];
} xiaotai_ui_ota_snapshot_t;

/* [any task] Nonblocking coherent copy on demand, no I/O. Caller initializes
 * version to XIAOTAI_UI_OTA_SNAPSHOT_VERSION and size to sizeof(*out).
 * Check this prefix first: INVALID_ARG on NULL, INVALID_SIZE on wrong size,
 * NOT_SUPPORTED on version mismatch or absent capability (hide entry),
 * BUSY on contention.
 * Errors leave output untouched. Only this snapshot authorizes OTA input.
 *
 * Stage limits before business admission (which may further clear bits):
 * IDLE/NO_UPDATE/CANCELLED/CONFIRMED -> CHECK; AVAILABLE -> CONFIRM_INSTALL;
 * DOWNLOADING -> CANCEL; FAILED -> RECHECK; all others -> zero. Clear CANCEL
 * before leaving download, never allow it during verification or commit.
 * RECHECK discards the old candidate and consent; it never retries installation.
 *
 * Post one local v3 request per explicit gesture via xiaotai_ui_post.
 * An external OTA action always returns NOT_ALLOWED before capability
 * or generation checks. Queue admission failure does not consume consent.
 * Reject malformed payloads with INVALID_ARG, missing capability with
 * NOT_SUPPORTED, zero/stale generations or disabled/duplicate requests with
 * INVALID_STATE. Reserve the action atomically with enqueue, publish zero
 * actions while pending, and recheck generation, stage and business admission
 * at owner dispatch.
 * Consume the generation once; issue a fresh never-reused generation for each
 * new opportunity (including replacement candidates and re-enabled actions).
 * Never retarget queued input or late results to another generation. */
xiaotai_err_t xiaotai_ui_ota_snapshot(xiaotai_ui_ota_snapshot_t *out);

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
    /* H264=1, MJPEG=2, H265=3. Bit (1u << mode) per direction.
     * xiaotai_video_duplex_bit(up, down) numbers pairs (1,1), (1,2),
     * (2,1), (2,2), (1,3), (2,3), (3,1), (3,2), (3,3) from bit 0 to 8. */
    uint8_t up_mask, down_mask;
    uint16_t duplex_mask;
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

/* ------------------------------------------- v3 on-demand read-only subviews */

typedef enum {
    XIAOTAI_UI_SETTING_VOLUME = 1,      /* 0..100 percent */
    XIAOTAI_UI_SETTING_SPEAKER_ENABLED, /* 0/1 */
    XIAOTAI_UI_SETTING_MIC_ENABLED,     /* 0/1 */
    XIAOTAI_UI_SETTING_MIC_SENSITIVITY, /* 1..5 */
    XIAOTAI_UI_SETTING_VOICE_GUIDE,     /* 0/1 */
    XIAOTAI_UI_SETTING_VOICE_WAKE,      /* 0/1 */
    XIAOTAI_UI_SETTING_BRIGHTNESS,      /* 0..100 percent */
    XIAOTAI_UI_SETTING_AUTO_SLEEP_S,    /* 0=never, or seconds (60/300/600/1800) */
    XIAOTAI_UI_SETTING_ACK_TONE,        /* xiaotai_ui_ack_tone_t */
    XIAOTAI_UI_SETTING_AI_VISION,       /* 0/1 */
    XIAOTAI_UI_SETTING_HOME_EMOTION,    /* 0..22 expression index */
    /* 1..100, higher is more sensitive. Only when supported_mask has this
     * bit. SETTING_SET changes sensitivity without enabling capture. Read
     * the effective (possibly quantized) value from wake_view.sensitivity.
     * VOICE_WAKE is still the only on/off switch. */
    XIAOTAI_UI_SETTING_WAKE_SENSITIVITY
} xiaotai_ui_setting_key_t;

typedef enum {
    XIAOTAI_UI_ACK_TONE_OFF = 0,
    XIAOTAI_UI_ACK_TONE_FEMALE,
    XIAOTAI_UI_ACK_TONE_MALE
} xiaotai_ui_ack_tone_t;

typedef struct {
    uint32_t supported_mask;    /* bit (1U << xiaotai_ui_setting_key_t) */
    uint16_t auto_sleep_s;      /* 0=never, otherwise seconds */
    uint8_t volume_percent;     /* 0..100 */
    uint8_t speaker_enabled;    /* 0/1 */
    uint8_t mic_enabled;        /* 0/1 */
    uint8_t mic_sensitivity;    /* 1..5 */
    uint8_t voice_guide;        /* 0/1 */
    uint8_t voice_wake;         /* 0/1 */
    uint8_t brightness_percent; /* 0..100 */
    uint8_t ack_tone;           /* xiaotai_ui_ack_tone_t */
    uint8_t ai_vision;          /* 0/1 */
    uint8_t home_emotion;       /* 0..22 */
    uint8_t saving_pending;     /* 0/1: async persistence in flight */
    uint8_t reserved[3];        /* must be zero */
} xiaotai_ui_settings_view_t;

typedef struct xiaotai_ui_network_view_value {
    int16_t rssi_dbm;      /* 0 when unknown or disconnected */
    uint8_t connected;     /* 0/1: link associated */
    uint8_t has_ipv4;      /* 0/1 */
    uint8_t signal_bars;   /* 0..3, or XIAOTAI_UI_SIGNAL_DISCONNECTED */
    uint8_t cloud_connected; /* 0/1: signaling/presence connected */
    uint8_t time_synced;   /* 0/1: wall clock synced */
    uint8_t channel;       /* radio channel, 0 if unknown */
    char ssid[33];         /* display-only SSID, empty when disconnected */
    char ipv4[16];         /* dotted IPv4 + NUL, empty if none */
    char mac[18];          /* "AA:BB:CC:DD:EE:FF" + NUL */
    char service_host[65]; /* display-only service host, no credentials */
} xiaotai_ui_network_view_t;

typedef struct {
    uint32_t uptime_s;
    uint32_t build_number;
    uint32_t internal_free_bytes;
    uint32_t internal_min_free_bytes;
    uint32_t bulk_free_bytes; /* 0 without external RAM */
    uint32_t online_count;
    uint32_t offline_count;
    uint32_t heartbeat_count;
    uint32_t publish_failures;
    uint8_t has_external_mem; /* 0/1 */
    uint8_t bound;            /* 0/1 */
    uint8_t audio_ready;      /* 0/1 */
    uint8_t camera_ready;     /* 0/1 */
    char firmware_version[24];
    char device_id[65];       /* display ID only, never device_key */
    char ai_role[65];         /* active AI role display name, empty if unset */
} xiaotai_ui_diag_view_t;

/* Same available direction as device contacts, for this WeChat revision.
 * Keep the 69-byte layout and the legacy member names. */
#define XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX 0U
typedef struct {
    uint8_t video_capable; /* legacy 0/1 hint only */
    uint8_t reserved[3];   /* [XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] = xiaotai_ui_call_video_dir_t, rest zero */
    char name[65];         /* UTF-8 display name, NUL-terminated; never carries wx_* credentials */
} xiaotai_ui_wechat_contact_t;

typedef enum {
    XIAOTAI_UI_CALL_DIR_OUTGOING = 0,
    XIAOTAI_UI_CALL_DIR_INCOMING,
    XIAOTAI_UI_CALL_DIR_MISSED
} xiaotai_ui_call_dir_t;

typedef struct {
    uint32_t timestamp_s;        /* Unix seconds when time synced, else 0 */
    uint32_t duration_s;         /* 0 for missed or unanswered calls */
    uint16_t contact_index;      /* device or WeChat index in contacts_generation */
    uint8_t contact_index_valid; /* 0/1 */
    uint8_t is_wechat;           /* 0=device, 1=WeChat */
    uint8_t direction;           /* xiaotai_ui_call_dir_t */
    uint8_t video;               /* 0=audio, 1=video */
    uint8_t end_reason;          /* xiaotai_ui_call_reason_t */
    uint8_t reserved;            /* must be zero */
    char peer[65];               /* UTF-8 display name, NUL-terminated */
} xiaotai_ui_recent_call_t;

/* [any task] Thread-safe nonblocking read-only copies gated by each subview's
 * nonzero revision in xiaotai_ui_snapshot_t (settings_revision,
 * network_revision, diag_revision, wechat_contacts_revision,
 * recent_calls_revision). No I/O, tokens, keys or credentials.
 * Indexed list queries read 0..wechat_count-1 and 0..recent_calls_count-1.
 * INVALID_ARG on NULL out or zero revision, INVALID_STATE on stale revision,
 * NOT_FOUND past the end, BUSY on contention. Errors leave outputs untouched. */
xiaotai_err_t xiaotai_ui_settings_view(uint64_t revision, xiaotai_ui_settings_view_t *out);
xiaotai_err_t xiaotai_ui_network_view(uint64_t revision, xiaotai_ui_network_view_t *out);
xiaotai_err_t xiaotai_ui_diag_view(uint64_t revision, xiaotai_ui_diag_view_t *out);
xiaotai_err_t xiaotai_ui_wechat_contact(uint64_t revision, uint16_t index, xiaotai_ui_wechat_contact_t *out);
xiaotai_err_t xiaotai_ui_recent_call(uint64_t revision, uint16_t index, xiaotai_ui_recent_call_t *out);

/* Optional local incoming-call list. [any task] Read on change or page entry,
 * using snapshot.revision and zero-based indexes until NOT_FOUND. The
 * primary ringing call comes first, then other pending invitations in
 * arrival order. A change in membership or order advances snapshot.revision.
 * Discard partial reads on INVALID_STATE (stale revision) or BUSY (no wait).
 *
 * Copy one RINGING call and its is_wechat flag (0 or 1) into separate caller
 * storage. No I/O, handles or credentials. INVALID_ARG on NULL or revision 0.
 * Errors leave both outputs untouched. Profiles without the optional reader
 * keep using snapshot.call and do not need to link this symbol.
 *
 * Use the displayed call.generation for ANSWER or REJECT, never the row
 * number or revision. Revalidate on the owner. Accept at most one offer,
 * explicitly decline the others and never retarget a stale decision. */
xiaotai_err_t xiaotai_ui_ringing_call(uint64_t revision, uint16_t index,
                                      xiaotai_ui_call_t *out, uint8_t *is_wechat);

/* Optional station controls. Read wifi_view at snapshot.network_revision.
 * Advance that revision on every Wi-Fi view change. list_revision is
 * nonzero as soon as the service is ready, even before the first scan.
 * A change to a row, selection or result invalidates old list revisions.
 * Pair the current SSID from network_view with current_security. Empty
 * current/candidate names have security OTHER. The scan may omit hidden
 * or non-displayable names. Never substitute a truncated name.
 * Security values match the network contract. Preserve the exact class
 * even for unsupported rows, where supported is zero. */
enum {
    XIAOTAI_UI_WIFI_OPEN = 0, XIAOTAI_UI_WIFI_WEP, XIAOTAI_UI_WIFI_WPA_PSK,
    XIAOTAI_UI_WIFI_WPA2_PSK, XIAOTAI_UI_WIFI_WPA_WPA2, XIAOTAI_UI_WIFI_WPA3,
    XIAOTAI_UI_WIFI_WPA2_WPA3, XIAOTAI_UI_WIFI_ENTERPRISE, XIAOTAI_UI_WIFI_OTHER
};
enum { XIAOTAI_UI_WIFI_JOIN = 1, XIAOTAI_UI_WIFI_REUSE, XIAOTAI_UI_WIFI_FORGET };
typedef struct xiaotai_ui_wifi_view_value {
    uint64_t list_revision, scan_sequence, connect_sequence, forget_sequence, rejected_sequence;
    /* Manual results, valid after the corresponding sequence leaves zero.
     * JOIN and REUSE share connect_sequence. rejected_sequence advances on
     * a rejected manual key. submission_error covers admission failures. */
    int32_t scan_error, connect_error, forget_error, submission_error;
    uint16_t count;
    uint8_t scanning, connecting, automatic, current_security, candidate_security;
    char candidate[33]; /* empty iff !connecting */
} xiaotai_ui_wifi_view_t;
typedef struct xiaotai_ui_wifi_row_value {
    char ssid[33];
    uint8_t security, supported, saved; /* saved: 0 absent, 1 saved, 2 rejected */
    int16_t rssi_dbm;
} xiaotai_ui_wifi_row_t;
typedef struct xiaotai_ui_wifi_profile_value {
    uint8_t security, hidden, confirm_current;
    char ssid[33], password[65];
} xiaotai_ui_wifi_profile_t;

/* [trusted local input only] Typed WIFI_PROFILE post. Use the same v3
 * request header, action mask, admission checks and queue as post.
 * value=JOIN, REUSE or FORGET, generation=list_revision. Select by
 * exact nonempty SSID plus security, never by name alone. JOIN uses an
 * empty password for OPEN. WPA_PSK, WPA2_PSK and WPA_WPA2 take 8..63 bytes
 * or 64 ASCII hex digits (either case). WPA3 and WPA2_WPA3 take 8..63
 * bytes. Exclude C0 and DEL. Only hidden JOIN can omit the revision.
 * REUSE and FORGET require a saved pair and empty password. Only FORGET
 * accepts confirm_current, required for the active identity even if absent
 * from scan. Check the current revision and identity again on dispatch.
 *
 * Null, unterminated, malformed or unused nonzero fields (including bytes
 * after a terminator) or ordinary post of WIFI_PROFILE: INVALID_ARG.
 * Unsupported security: NOT_SUPPORTED. Missing confirmation: NOT_ALLOWED.
 * Stale revision: INVALID_STATE. Nonblocking, BUSY on contention. Copy
 * only on admission. Caller wipes the entire profile on return. Wipe the
 * full internal buffers, including tails, on completion, failed submission,
 * cancellation and shutdown. No key in logs, events, snapshots or general
 * requests. Results appear in the network-revision-bound Wi-Fi view. */
xiaotai_err_t xiaotai_ui_post_wifi_local(const xiaotai_ui_request_t *request,
                                          const xiaotai_ui_wifi_profile_t *profile);

/* Local observation and recognition. These are display values, never a
 * microphone sample, picture, model handle, service payload or account identifier. */
enum {
    XIAOTAI_UI_SOUND_OFF, XIAOTAI_UI_SOUND_WARMUP, XIAOTAI_UI_SOUND_LISTENING,
    XIAOTAI_UI_SOUND_CAPTURING, XIAOTAI_UI_SOUND_TAIL, XIAOTAI_UI_SOUND_SUSPENDED,
    XIAOTAI_UI_SOUND_BACKPRESSURE, XIAOTAI_UI_SOUND_ERROR, XIAOTAI_UI_SOUND_COOLING
};
enum {
    XIAOTAI_UI_WAKE_OFF, XIAOTAI_UI_WAKE_WAITING, XIAOTAI_UI_WAKE_WARMUP,
    XIAOTAI_UI_WAKE_LISTENING, XIAOTAI_UI_WAKE_COOLDOWN, XIAOTAI_UI_WAKE_ERROR,
    XIAOTAI_UI_WAKE_STOPPED
};
enum {
    XIAOTAI_UI_OBSERVE_OFF, XIAOTAI_UI_OBSERVE_STARTING, XIAOTAI_UI_OBSERVE_ACTIVE,
    XIAOTAI_UI_OBSERVE_PAUSED, XIAOTAI_UI_OBSERVE_ERROR
};
enum {
    XIAOTAI_UI_ALERT_OFF, XIAOTAI_UI_ALERT_ARMED, XIAOTAI_UI_ALERT_PENDING,
    XIAOTAI_UI_ALERT_REQUESTED, XIAOTAI_UI_ALERT_BUSY, XIAOTAI_UI_ALERT_UNAVAILABLE,
    XIAOTAI_UI_ALERT_FAILED, XIAOTAI_UI_ALERT_EXPIRED, XIAOTAI_UI_ALERT_AUTH_LOST
};
/* Slot i describes one product-defined event. The same bit (1u << i)
 * identifies that slot in available, detected, confirmed and reason.
 * Slots are stable for a binding. A nonzero event_id is a product key,
 * never an ABI-wide classification. The score is in thousandths. */
#define XIAOTAI_UI_OBSERVATION_SLOTS 4U
typedef struct {
    uint16_t event_id, score_milli;
} xiaotai_ui_observation_slot_t;

typedef struct {
    uint64_t triggered, rejected, gaps, valid_samples;
    uint64_t inferences, inference_total_us, inference_max_us;
    uint32_t working_bytes, budget_bytes; /* optional, zero if unknown */
    int32_t error;
    uint16_t score_milli, max_score_milli, threshold_milli, pcm_peak; /* 0..1000, PCM 0..32768 */
    uint8_t state, sensitivity, ready, subscribed;
} xiaotai_ui_wake_view_t;

typedef struct {
    xiaotai_ui_observation_slot_t slots[XIAOTAI_UI_OBSERVATION_SLOTS];
    int32_t error;
    uint8_t state, enabled, available, detected, confirmed;
    uint8_t armed, alert_state, reason;
    char name[65]; /* selected display name, empty after authorization loss */
} xiaotai_ui_observation_view_t;

/* Presentation chooses localized text for these codes. */
/* SOUND_CONTROL subcommands use generation zero except REPLAY.
 * A missing capability is NOT_SUPPORTED. Enabling capture requires an
 * authorized binding and local consent. Disabling cancels recording,
 * outstanding results and speech. Navigation never grants permission. */
enum {
    XIAOTAI_UI_SOUND_ENABLE = 1,   /* value 0/1 */
    XIAOTAI_UI_SOUND_COOLDOWN,     /* value in seconds from the advertised options */
    XIAOTAI_UI_SOUND_SPEECH,       /* value 0/1, disabling also stops speech */
    XIAOTAI_UI_SOUND_REPLAY,       /* generation=results_revision, value=row in [0,count) */
    XIAOTAI_UI_SOUND_STOP,         /* idempotent, value=0 */
    XIAOTAI_UI_SOUND_REFRESH       /* refresh policy only, value=0 */
};
/* REPLAY rejects zero generation (INVALID_ARG), stale results (INVALID_STATE),
 * missing row (NOT_FOUND) or missing speech for that row (NOT_SUPPORTED).
 * Never substitute another row or retry on a later result set. */

enum {
    XIAOTAI_UI_RESULT_NONE, XIAOTAI_UI_RESULT_PENDING, XIAOTAI_UI_RESULT_READY,
    XIAOTAI_UI_RESULT_UNAVAILABLE, XIAOTAI_UI_RESULT_FAILED, XIAOTAI_UI_RESULT_EXPIRED
};
#define XIAOTAI_UI_COOLDOWN_OPTIONS 8U
typedef struct {
    uint64_t results_revision, config_revision;
    int64_t remaining; /* -1 when not metered */
    uint32_t cooldown_ms, preroll_ms, event_ms;
    int32_t error; /* last xiaotai_err_t, zero if none */
    uint16_t cooldown_s, pending, active;
    uint16_t controls; /* bit 1u << SOUND_CONTROL subcommand */
    uint16_t options_s[XIAOTAI_UI_COOLDOWN_OPTIONS];
    uint8_t option_count; /* 0..COOLDOWN_OPTIONS, zero for a fixed cooldown */
    uint8_t state, requested, enabled, running; /* consent, admission, actual capture */
    uint8_t configured, config_valid, allowed;
    uint8_t detector_ready, speech_enabled, speech_playing, speech_available;
    uint8_t count; /* result rows, not the number of active jobs */
} xiaotai_ui_sound_view_t;

typedef struct {
    uint8_t has_result, has_alarm, alarm, speech_ready, label_count; /* alarm valid only with has_alarm */
    uint8_t status, speech_status; /* XIAOTAI_UI_RESULT_* */
    char name[128]; /* scheme display name */
} xiaotai_ui_sound_result_t;

enum { XIAOTAI_UI_SOUND_SUMMARY, XIAOTAI_UI_SOUND_UNCERTAINTY, XIAOTAI_UI_SOUND_LABEL };
#define XIAOTAI_UI_SOUND_TEXT_MAX 65535U
typedef struct {
    uint16_t next; /* next byte offset, 0 after the final chunk */
    char text[193];
} xiaotai_ui_sound_text_t;

typedef struct {
    uint64_t wake, observation, sound;
} xiaotai_ui_local_revisions_t;

/* [trusted local display only] Nonblocking cached copies, no I/O.
 * local_revisions returns the independent revision of each optional view,
 * zero if unavailable. Use its matching nonzero value for wake_view,
 * observation_view or sound_view. Each changes only with its own visible
 * content or authorization, never just because snapshot.revision or the
 * clock changed. Local updates need not republish the global snapshot.
 * For wifi_view use snapshot.network_revision, for wifi_row list_revision.
 * For sound_result/text use sound_view.results_revision and 0..count-1.
 * Row revisions are nonzero while readable and change on replacement,
 * including identical data under a new binding. Never reuse a revision.
 * Invalidate and clear all private results on authorization loss.
 *
 * For LABEL use 0..label_count-1, otherwise label must be zero. Each field
 * is at most SOUND_TEXT_MAX UTF-8 bytes, excluding NUL. Start at byte offset
 * 0, then echo next. Copy at most 192 whole UTF-8 bytes and terminate.
 * A nonfinal next must advance strictly without wrapping. At the end
 * (including empty fields) return empty text and next=0. Past end, unknown
 * row or label: NOT_FOUND. Oversized source: INVALID_SIZE. Null, zero
 * revision, unknown field, unused label or mid-character offset: INVALID_ARG.
 * Stale revision: INVALID_STATE. Contention: BUSY. Unavailable capability:
 * NOT_SUPPORTED. Errors leave outputs untouched. Optional functions are
 * linked only on targets that have a provider. */
xiaotai_err_t xiaotai_ui_local_revisions(xiaotai_ui_local_revisions_t *out);
xiaotai_err_t xiaotai_ui_wifi_view(uint64_t revision, xiaotai_ui_wifi_view_t *out);
xiaotai_err_t xiaotai_ui_wifi_row(uint64_t revision, uint16_t index, xiaotai_ui_wifi_row_t *out);
xiaotai_err_t xiaotai_ui_wake_view(uint64_t revision, xiaotai_ui_wake_view_t *out);
xiaotai_err_t xiaotai_ui_observation_view(uint64_t revision, xiaotai_ui_observation_view_t *out);
xiaotai_err_t xiaotai_ui_sound_view(uint64_t revision, xiaotai_ui_sound_view_t *out);
xiaotai_err_t xiaotai_ui_sound_result(uint64_t revision, uint16_t index, xiaotai_ui_sound_result_t *out);
xiaotai_err_t xiaotai_ui_sound_text(uint64_t revision, uint16_t index, uint8_t field,
                                     uint8_t label, uint16_t offset, xiaotai_ui_sound_text_t *out);

/* [trusted local display only] Copy the four digits and NUL only for an
 * active room created here. Never publish in the general snapshot, expose
 * to external commands or return an invite password. Wipe after display.
 * INVALID_ARG on null or zero generation, INVALID_STATE on stale/inactive,
 * NOT_FOUND if not created here, NOT_ALLOWED for external callers, BUSY
 * on contention. Clear the entire non-null output on failure. */
xiaotai_err_t xiaotai_ui_room_password_local(uint64_t room_generation, xiaotai_ui_room_password_t *out);

/* [any task] One nonblocking copy per user action. OK means queued only.
 * BUSY on contention/full queue, NOT_FOUND if unregistered (except known
 * OTA actions: NOT_SUPPORTED on missing capability), INVALID_STATE for
 * disabled or stale targets. Recheck on owner dispatch. Only the local
 * input path may control an update, confirm personal approval, replay
 * binding code audio, or trigger local reprovisioning / factory reset.
 * Open channels must use the
 * external entry, which returns NOT_ALLOWED for local-only actions (including
 * all binding and OTA actions, REPROVISION and FACTORY_RESET). Never infer origin from
 * payload. */
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request);
xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *request);

#if defined(__cplusplus)
#define XIAOTAI_UI_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define XIAOTAI_UI_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif

#ifdef XIAOTAI_UI_STATIC_ASSERT
XIAOTAI_UI_STATIC_ASSERT(XIAOTAI_UI_CONTRACT_VERSION == 3U, "ui contract v3");
XIAOTAI_UI_STATIC_ASSERT(XIAOTAI_UI_OTA_RECHECK < 64, "ui action IDs fit 64-bit mask");
XIAOTAI_UI_STATIC_ASSERT(XIAOTAI_UI_ALERT_DISARM < 64, "optional controls fit action mask");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_ota_snapshot_t) == 88U, "OTA snapshot fixed layout");
XIAOTAI_UI_STATIC_ASSERT(XIAOTAI_UI_SETTING_HOME_EMOTION < 32, "setting keys fit 32-bit mask");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_request_t) == 32U, "request fixed 32-byte ABI");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_snapshot_t) <= 608U, "hot snapshot SRAM/stack budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_snapshot_t) <= UINT16_MAX, "snapshot size fits uint16_t");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_settings_view_t) <= 32U, "settings subview budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_network_view_t) <= 160U, "network subview budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_diag_view_t) <= 224U, "diag subview budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_wechat_contact_t) <= 72U, "wechat contact budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_recent_call_t) <= 96U, "recent call budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_local_revisions_t) == 24U, "independent view revisions");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_wifi_view_t) <= 104U, "wifi_view budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_wifi_row_t) <= 40U, "wifi_row budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_wifi_profile_t) <= 104U, "wifi_profile budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_wake_view_t) <= 88U, "wake_view budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_observation_view_t) <= 96U, "observation_view budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_sound_view_t) <= 80U, "sound_view budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_sound_result_t) <= 136U, "sound_result budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_sound_text_t) <= 196U, "sound_text budget");
#undef XIAOTAI_UI_STATIC_ASSERT
#endif

#ifdef __cplusplus
}
#endif
