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

    /* Optional trusted local controls. Check snapshot.actions before posting.
     * Append-only IDs, outside the v2 enum. No external origin (including Lua)
     * may use these actions: post_external returns NOT_ALLOWED. Unless specified,
     * use generation=value=0. For REPLAY set generation=results_revision.
     * muted, invite and reserved must be zero. Admission
     * is nonblocking; ② rechecks target and permission before any side effect. */
    XIAOTAI_UI_AI_INTERRUPT = 38,   /* active ai.generation; keep the session */
    XIAOTAI_UI_NETWORK_RETRY = 39,  /* retry the current connection, never erase a profile */
    XIAOTAI_UI_WIFI_SCAN = 40,      /* one user-requested scan */
    XIAOTAI_UI_WIFI_PROFILE = 41,   /* only via post_wifi_local with a profile */
    XIAOTAI_UI_SOUND_ENABLE = 42,   /* value 0/1; 1 requires a bound device and local consent */
    XIAOTAI_UI_SOUND_COOLDOWN = 43, /* value 30, 60 or 120 seconds */
    XIAOTAI_UI_SOUND_SPEECH = 44,   /* value 0/1, stop playback when disabled */
    XIAOTAI_UI_SOUND_REPLAY = 45,   /* current nonzero results_revision, no automatic retry */
    XIAOTAI_UI_SOUND_STOP = 46,     /* idempotent local speech stop */
    XIAOTAI_UI_SOUND_PAGE = 47,     /* value 0/1; exit stops playback, does not enable capture */
    XIAOTAI_UI_SOUND_REFRESH = 48,  /* fetch configuration, no capture */
    XIAOTAI_UI_WAKE_LEVEL = 49,     /* value 0 off, 1 high, 2 medium, 3 low */
    XIAOTAI_UI_OBSERVE = 50,        /* 0 stop/disarm, 1 local only, 2 leave page (stop unless armed) */
    XIAOTAI_UI_ALERT_ARM = 51,      /* wechat_contacts_revision + zero-based value, see below */
    XIAOTAI_UI_ALERT_DISARM = 52    /* invalidate target and queued alert, even when offline */
};

/* ALERT_ARM requires explicit confirmation, a bound device and a routable
 * contact. Resolve the selected contact on its original book, not by name.
 * Invalidate on authorization loss or replacement of the selected identity.
 * Voice wake has a single setting. WAKE_LEVEL=0 disables VOICE_WAKE; an
 * enabled level sets its sensitivity. VOICE_WAKE off takes precedence.
 * SOUND_ENABLE=0 also cancels outstanding capture and result playback.
 * Neither observing nor leaving a page grants permission to call. */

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
 * All binding actions (including BIND_REPLAY_CODE), REPROVISION and
 * FACTORY_RESET are local-only; external post returns NOT_ALLOWED.
 * For an existing call, binding or other session, echo its nonzero
 * generation, never "whichever is current". Zero every unused field. */
typedef struct {
    uint16_t version, size;
    uint8_t action, muted;
    uint16_t value; /* device/wechat index, percent, or setting value */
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
    XIAOTAI_UI_BIND_REASON_NETWORK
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
    uint8_t bind_reason;               /* xiaotai_ui_bind_reason_t */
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
    uint8_t reserved_v3[5];            /* must be zero */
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
    XIAOTAI_UI_SETTING_HOME_EMOTION     /* 0..22 expression index */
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

typedef struct {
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

typedef struct {
    uint8_t video_capable; /* 0/1 */
    uint8_t reserved[3];   /* must be zero */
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

/* Optional local Wi-Fi management. A scan never exposes a saved key. The
 * status query uses snapshot.network_revision; rows use the returned list
 * revision. A change of identity, saved state or order invalidates old rows.
 * The scan can omit hidden or non-displayable names. forget_sequence and
 * rejected_sequence start at zero and advance on a completed forget or a
 * rejected manual key respectively. current_security is UNSUPPORTED when
 * disconnected. The current SSID and IPv4 address are in network_view. */
enum {
    XIAOTAI_UI_WIFI_OPEN = 0, XIAOTAI_UI_WIFI_WPA_PSK, XIAOTAI_UI_WIFI_WPA2_PSK,
    XIAOTAI_UI_WIFI_UNSUPPORTED
};
enum { XIAOTAI_UI_WIFI_JOIN = 1, XIAOTAI_UI_WIFI_REUSE, XIAOTAI_UI_WIFI_FORGET };

typedef struct {
    uint64_t list_revision, forget_sequence, rejected_sequence;
    int32_t forget_error; /* xiaotai_err_t; valid after first completed forget */
    uint16_t count;
    uint8_t scanning, connecting, automatic, current_security;
    char candidate[33];
    char status[96]; /* fixed display text only */
} xiaotai_ui_wifi_view_t;

typedef struct {
    char ssid[33];
    uint8_t security, saved; /* 0 absent, 1 saved, 2 last key rejected */
    int16_t rssi_dbm;
} xiaotai_ui_wifi_row_t;

typedef struct {
    uint8_t security, hidden, confirm_current;
    char ssid[33], password[65];
} xiaotai_ui_wifi_profile_t;

/* [trusted local input only] Typed WIFI_PROFILE post. Use the same v3
 * request header/action mask, admission rules and queue as post, with
 * action = WIFI_PROFILE. value = JOIN, REUSE or
 * FORGET, generation = list_revision. Exact nonempty SSID plus security.
 * hidden applies only to JOIN, confirm_current only to FORGET.
 * JOIN uses empty password for OPEN or 8..63 passphrase
 * bytes / 64 hex digits for WPA(2). Hidden manual JOIN alone may omit the
 * revision. REUSE and FORGET require a saved identity and empty password.
 * The active saved network may also be forgotten when absent from scan.
 * FORGET of the active identity requires confirm_current=1. Reject unused
 * nonzero fields, unsupported security, malformed or unterminated input (INVALID_ARG).
 * Stale identity or conflicting state: INVALID_STATE. Missing local approval:
 * NOT_ALLOWED. Copy on admission, BUSY rather than blocking. Recheck on
 * dispatch. Caller wipes its copy on return. Wipe each internal copy on
 * completion, cancellation or failure.
 * No credential in the regular post, logs, snapshots or external requests.
 * Null pointers: INVALID_ARG. The ordinary local post rejects WIFI_PROFILE
 * with INVALID_ARG. Completion is reported through the refreshed subview. */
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
enum { XIAOTAI_UI_ALERT_FIRE = 1, XIAOTAI_UI_ALERT_FALL = 2 };

typedef struct {
    uint64_t triggered, rejected, gaps, valid_samples;
    uint64_t inferences, inference_total_us, inference_max_us;
    uint32_t arena_used, arena_capacity;
    int32_t error;
    uint16_t score_milli, max_score_milli, threshold_milli, pcm_peak; /* 0..1000, PCM 0..32768 */
    uint8_t state, level, ready, subscribed; /* level as in WAKE_LEVEL */
} xiaotai_ui_wake_view_t;

typedef struct {
    int32_t error;
    uint8_t state, enabled, available, detected, confirmed;
    uint8_t fire_percent, fall_percent; /* 0..100 */
    uint8_t armed, alert_state, reason;
    char name[65]; /* selected display name; empty after authorization loss */
} xiaotai_ui_observation_view_t; /* available/detected/confirmed/reason are FIRE (1) / FALL (2) bit masks */

typedef struct {
    uint64_t results_revision, config_revision;
    int64_t remaining; /* -1 when not metered */
    uint32_t cooldown_ms, preroll_ms, event_ms;
    uint16_t cooldown_s, pending, active;
    uint8_t state, requested, enabled, running; /* local consent, admitted, actually capturing */
    uint8_t configured, config_valid, allowed; /* service present, fresh policy, service permits use */
    uint8_t detector_ready, speech_enabled, speech_playing, speech_available;
    uint8_t count; /* result rows, not the number of active jobs */
    char status[80], error[80]; /* fixed display reasons only */
} xiaotai_ui_sound_view_t;

typedef struct {
    uint8_t has_result, has_alarm, alarm, speech_ready, label_count; /* alarm valid only with has_alarm */
    char name[128]; /* scheme display name */
    char status[24], speech_status[24];
} xiaotai_ui_sound_result_t;

enum { XIAOTAI_UI_SOUND_SUMMARY, XIAOTAI_UI_SOUND_UNCERTAINTY, XIAOTAI_UI_SOUND_LABEL };
typedef struct {
    uint16_t next; /* next byte offset, 0 after the final chunk */
    char text[193];
} xiaotai_ui_sound_text_t;

/* [trusted local display only] Nonblocking cached copies. For wifi_view use
 * network_revision, wifi_row list_revision, wake/observation/sound_view
 * snapshot.revision. Read rows and results in 0..count-1. Each list
 * revision and results_revision is nonzero
 * while readable, changes on replacement (including identical lists under a
 * new binding), and gates all indexed reads. Request a fresh snapshot after
 * INVALID_STATE. Read on change or page entry, no I/O. Clear cached private
 * results immediately on binding loss. No cross-user reads.
 *
 * For sound_result/text use sound_view.results_revision and 0..count-1.
 * For LABEL use 0..label_count-1; otherwise label must be zero. Start at
 * offset 0, then echo next until zero. Never split a UTF-8 character, empty
 * fields return empty text and next=0. Past end or unknown row: NOT_FOUND.
 * Null, zero revision, unknown field or non-character boundary: INVALID_ARG.
 * Stale revision: INVALID_STATE; contention: BUSY; unavailable capability:
 * NOT_SUPPORTED. Errors leave outputs untouched. These optional symbols
 * require an explicitly selected provider. Other builds omit callers and
 * providers and never advertise the corresponding actions. */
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
 * BUSY on contention/full queue, NOT_FOUND if unregistered, INVALID_STATE
 * for disabled or stale targets. Recheck on owner dispatch. Only the local
 * input path may confirm personal approval, replay binding code audio, or
 * trigger local reprovisioning / factory reset. Open channels must use the
 * external entry, which returns NOT_ALLOWED for local-only actions (including
 * all binding actions, REPROVISION and FACTORY_RESET). Never infer origin from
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
XIAOTAI_UI_STATIC_ASSERT(XIAOTAI_UI_VIEW_TALKBACK_STOP < 64, "ui action IDs fit 64-bit mask");
XIAOTAI_UI_STATIC_ASSERT(XIAOTAI_UI_SETTING_HOME_EMOTION < 32, "setting keys fit 32-bit mask");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_request_t) == 32U, "request fixed 32-byte ABI");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_snapshot_t) <= 608U, "hot snapshot SRAM/stack budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_snapshot_t) <= UINT16_MAX, "snapshot size fits uint16_t");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_settings_view_t) <= 32U, "settings subview budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_network_view_t) <= 160U, "network subview budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_diag_view_t) <= 224U, "diag subview budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_wechat_contact_t) <= 72U, "wechat contact budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_recent_call_t) <= 96U, "recent call budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_wifi_view_t) <= 168U, "wifi_view budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_wifi_row_t) <= 40U, "wifi_row budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_wifi_profile_t) <= 104U, "wifi_profile budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_wake_view_t) <= 88U, "wake_view budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_observation_view_t) <= 84U, "observation_view budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_sound_view_t) <= 224U, "sound_view budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_sound_result_t) <= 184U, "sound_result budget");
XIAOTAI_UI_STATIC_ASSERT(sizeof(xiaotai_ui_sound_text_t) <= 196U, "sound_text budget");
#undef XIAOTAI_UI_STATIC_ASSERT
#endif

#ifdef __cplusplus
}
#endif
