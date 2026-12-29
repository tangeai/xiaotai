// SPDX-License-Identifier: MIT
#pragma once
/* Generated product policy. Publish the record and all referenced data as
 * const objects with static lifetime. Strings are NUL-terminated UTF-8.
 * Counts are element counts, with no sentinel. A positive count requires
 * a non-NULL pointer. No field transfers ownership to a consumer. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_PRODUCT_POLICY_VERSION 1U

/* For fields with a has_* flag, false selects the default. Explicit zero
 * is distinct from omission and must still pass the field's range check. */
#define XIAOTAI_DEFAULT_RING_TIMEOUT_S 30U
#define XIAOTAI_DEFAULT_HEADLESS_MIN_VOLUME_PCT 35U
#define XIAOTAI_DEFAULT_TIMEZONE_OFFSET_MIN 480
#define XIAOTAI_DEFAULT_RESCUE_HOLD_MS 10000U

typedef enum {
    XIAOTAI_POLICY_DEFAULT = 0,
    XIAOTAI_POLICY_ENABLED = 1,
    XIAOTAI_POLICY_DISABLED = 2
} xiaotai_policy_mode_t;

typedef enum {
    XIAOTAI_DISPLAY_CONTENT_NONE = 0,
    XIAOTAI_DISPLAY_CONTENT_FULL,
    XIAOTAI_DISPLAY_CONTENT_STATUS,
    XIAOTAI_DISPLAY_CONTENT_EYES,
    XIAOTAI_DISPLAY_CONTENT_CUSTOM
} xiaotai_display_content_t;

typedef enum {
    XIAOTAI_LAYOUT_AUTO = 0,
    XIAOTAI_LAYOUT_LARGE,
    XIAOTAI_LAYOUT_COMPACT,
    XIAOTAI_LAYOUT_NONE
} xiaotai_layout_t;

typedef enum {
    XIAOTAI_ANSWER_MANUAL = 0,
    XIAOTAI_ANSWER_WHITELIST_AUTO,
    XIAOTAI_ANSWER_ALWAYS_AUTO
} xiaotai_answer_mode_t;

typedef enum {
    XIAOTAI_CAMERA_PERMIT_MANUAL_CONFIRM = 0,
    XIAOTAI_CAMERA_PERMIT_WHITELIST_AUTO,
    XIAOTAI_CAMERA_PERMIT_AUTO
} xiaotai_camera_permit_t;

typedef enum {
    XIAOTAI_VIDEO_MISMATCH_REJECT = 0,
    XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO
} xiaotai_video_mismatch_t;

typedef enum {
    XIAOTAI_BUSY_REJECT = 0,
    XIAOTAI_BUSY_PREEMPT_BY_PRIORITY
} xiaotai_busy_policy_t;

typedef struct {
    xiaotai_answer_mode_t answer_mode;
    uint8_t auto_answer_delay_s;     /* 0..30, only for automatic answer */
    xiaotai_camera_permit_t camera_permit;
    xiaotai_video_mismatch_t video_mismatch;
    xiaotai_busy_policy_t busy_policy;
    bool resume_room_after_call;
    bool has_ring_timeout_s;
    uint8_t ring_timeout_s;          /* 5..180 when present */
} xiaotai_call_policy_t;

typedef enum {
    XIAOTAI_ARB_POLICY_PHONE = 0,
    XIAOTAI_ARB_POLICY_DOORBELL,
    XIAOTAI_ARB_POLICY_CARE,
    XIAOTAI_ARB_POLICY_CUSTOM
} xiaotai_arb_policy_t;

/* Indices into priority_rank, independent of the resources being leased. */
typedef enum {
    XIAOTAI_ARB_DOMAIN_ALARM = 0,
    XIAOTAI_ARB_DOMAIN_EMERGENCY,
    XIAOTAI_ARB_DOMAIN_CALL,
    XIAOTAI_ARB_DOMAIN_LIVE_VIEW,
    XIAOTAI_ARB_DOMAIN_ROOM,
    XIAOTAI_ARB_DOMAIN_AI_TALK,
    XIAOTAI_ARB_DOMAIN_COUNT
} xiaotai_arb_domain_t;

typedef struct {
    xiaotai_arb_policy_t policy;
    /* Higher ranks take precedence. Equal ranks grant no preemption.
     * An all-zero table selects the preset. CUSTOM requires explicit ranks. */
    uint8_t priority_rank[XIAOTAI_ARB_DOMAIN_COUNT];
} xiaotai_arbitration_policy_t;

/* Zero in any slot selects that gesture's existing framework threshold. */
typedef struct {
    uint32_t debounce_ms;       /* default 20 */
    uint32_t long_ms;           /* default 700 */
    uint32_t double_window_ms;  /* default 320 */
    uint32_t room_ptt_ms;       /* default 250 */
    uint32_t reprovision_ms;    /* default 3000 */
} xiaotai_key_timings_t;

/* One override per state.key.gesture. Absent rules retain default bindings. */
typedef struct {
    const char *state;
    const char *key;           /* standard key name, including aux1 and aux2 */
    const char *gesture;
    const char *action;        /* registered action, "custom:<action>", or NULL to unbind */
} xiaotai_key_binding_rule_t;

typedef struct {
    xiaotai_policy_mode_t mode;       /* DEFAULT enables the single-key rescue */
    uint32_t hold_ms;                 /* 5000..30000, zero selects the default hold */
    xiaotai_policy_mode_t combo_mode; /* DEFAULT enables the independent combination */
} xiaotai_rescue_key_policy_t;

/* Stable bit assignments for the two voice masks. */
enum {
    XIAOTAI_VOICE_INTENT_CALL_CONTACT  = 1U << 0,
    XIAOTAI_VOICE_INTENT_CALL_ANSWER   = 1U << 1,
    XIAOTAI_VOICE_INTENT_CALL_REJECT   = 1U << 2,
    XIAOTAI_VOICE_INTENT_CALL_HANGUP   = 1U << 3,
    XIAOTAI_VOICE_INTENT_ROOM_JOIN     = 1U << 4,
    XIAOTAI_VOICE_INTENT_ROOM_LEAVE    = 1U << 5,
    XIAOTAI_VOICE_INTENT_ROOM_CREATE   = 1U << 6,
    XIAOTAI_VOICE_INTENT_ROOM_PTT      = 1U << 7,
    XIAOTAI_VOICE_INTENT_PROVISIONING  = 1U << 8,
    XIAOTAI_VOICE_INTENT_FACTORY_RESET = 1U << 9,
    XIAOTAI_VOICE_INTENT_VOLUME        = 1U << 10,
    XIAOTAI_VOICE_INTENT_AI_TALK       = 1U << 11
};

/* Build-time validation resolves XIAOTAI_POLICY_DEFAULT (0), including
 * zero-initialized records, against the selected device's input capabilities.
 * Resolve force_wake_headless_mode first: DEFAULT means true. When true,
 * devices with neither touch input nor usable physical keys require voice
 * fallback. For enabled_mode, DEFAULT means true exactly when this fallback
 * is required and false otherwise. */
typedef struct {
    xiaotai_policy_mode_t enabled_mode; /* DISABLED overrides wake and intent settings */
    xiaotai_policy_mode_t force_wake_headless_mode;
    /* Layer 2 decides. Masks must be disjoint. Unspecified intents retain
     * conservative defaults. Zero masks grant no high-risk actions. */
    uint32_t allowed_intents_mask;
    uint32_t forbidden_intents_mask;
    bool custom_skills_passthrough;
} xiaotai_voice_policy_t;

typedef struct {
    xiaotai_key_timings_t key_timings;
    const xiaotai_key_binding_rule_t *key_bindings;
    size_t key_binding_count;
    xiaotai_rescue_key_policy_t rescue_key;
    xiaotai_voice_policy_t voice;
} xiaotai_interaction_policy_t;

typedef struct {
    bool require_local_confirm;
    bool has_headless_min_volume_pct;
    uint8_t headless_min_volume_pct; /* 0..100, explicit zero respects mute */
} xiaotai_binding_policy_t;

typedef enum {
    XIAOTAI_OTA_HEADLESS_CLOUD_CONFIRMED = 0,
    XIAOTAI_OTA_HEADLESS_AUTO_IDLE = 1,
    XIAOTAI_OTA_HEADLESS_MANUAL_ONLY = 2
} xiaotai_ota_headless_policy_t;

typedef struct {
    xiaotai_ota_headless_policy_t headless_policy;
} xiaotai_ota_policy_t;

typedef struct {
    const char *title;
    const char *subtitle;
    const char *footer;
} xiaotai_portal_branding_t;

/* NULL lists inherit defaults. A non-NULL list with count zero is explicitly empty. */
typedef struct {
    bool has_timezone_offset;
    int16_t timezone_offset_min; /* -720..840 minutes east of UTC, explicit zero is UTC */
    const char *const *dns_servers;
    size_t dns_server_count;
    const char *const *ntp_servers;
    size_t ntp_server_count;
} xiaotai_network_defaults_t;

typedef struct {
    const char *display_name;   /* 1..32 bytes */
    const char *ap_ssid_prefix; /* 1..16 ASCII bytes */
    const char *bind_base_url;  /* HTTPS */
    xiaotai_portal_branding_t portal;
    xiaotai_network_defaults_t network_defaults;
    /* Complete service discovery URL (http:// or https://), at most 255 visible
     * ASCII bytes excluding NUL. Explicit runtime or board settings take
     * precedence over this value. NULL inherits the default discovery URL. */
    const char *discovery_url;
} xiaotai_branding_policy_t;

/* Generated records set both header fields. A zero-initialized record
 * represents omitted policy with conservative defaults, without an app
 * selection. policy_version is independent of the manifest schema version. */
typedef struct xiaotai_product_policy {
    size_t struct_size;        /* sizeof(xiaotai_product_policy_t) */
    uint32_t policy_version;   /* XIAOTAI_PRODUCT_POLICY_VERSION */
    const char *product_id;
    const char *home_app;      /* one of applications */
    const char *const *applications;
    size_t application_count;
    xiaotai_display_content_t display_content;
    xiaotai_layout_t layout;
    xiaotai_call_policy_t call_policy;
    xiaotai_arbitration_policy_t arbitration;
    xiaotai_interaction_policy_t interaction;
    xiaotai_binding_policy_t binding;
    xiaotai_ota_policy_t ota;
    xiaotai_branding_policy_t branding;
} xiaotai_product_policy_t;

#ifdef __cplusplus
}
#endif
