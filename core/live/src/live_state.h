// SPDX-License-Identifier: MIT
#pragma once
/* Internal shared state between live_business.c, live_session.c, and
 * live_diagnostics.c inside core/desk/src/. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "desk_config.h"
#include "live_internal.h"
#include "xiaotai/ai_wire.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"
#include "xiaotai/resource_lease.h"

#define LIVE_MAX_DEVICES XIAOTAI_DESK_CONTACTS_MAX
#define LIVE_MAX_WECHATS XIAOTAI_DESK_CONTACTS_MAX
#define LIVE_MAX_RECENT_CALLS 16U
#define LIVE_QUEUE_CAP 32U
#define LIVE_AI_IO_CAP 6U
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
/* Leave room for three declines even when a previous burst is draining. */
#define LIVE_CALL_NOTICE_CAP 7U
#else
#define LIVE_CALL_NOTICE_CAP 4U
#endif
#define LIVE_DIAL_END_CAP 4U
#define LIVE_AI_CONNECT_TIMEOUT_MS 20000U
#define LIVE_AI_HANDSHAKE_TIMEOUT_MS 10000U
#define LIVE_RTC_DRAIN_RETRY_MS 80U
#define LIVE_PASSIVE_VIEW_RETRY_BASE_MS 1000U
#define LIVE_PASSIVE_VIEW_RETRY_MAX_MS 30000U
#define LIVE_LEASE_HANDOFF_TIMEOUT_US 3000000LL
#define LIVE_SYS_DRAIN_TIMEOUT_MS 3000U
#define LIVE_BUSY_WAIT_MS 16000U /* outlasts one background HTTP request (15 s) */
#define LIVE_BUSY_POLL_MS 20U
#define LIVE_ROOM_CLOSED_TRACK_CAP 4U

typedef struct {
    xiaotai_lease_key_t key;
    uint32_t mask;
    bool active;
    bool granted;
    bool returning;
    bool reclaimed;
} live_lease_t;

/* The platform session takes one business request at a time and answers BUSY to
 * the others. A step that meets BUSY is asked again under this limit. */
typedef struct {
    uint64_t gen;
    uint64_t online_gen;
    int64_t deadline_us;
    bool pending;
} live_busy_wait_t;

/* Owner steps asked again from the drain retry timer, by RTC generation. */
typedef enum {
    LIVE_BUSY_CONNECT = 0,
    LIVE_BUSY_PUMP,
    LIVE_BUSY_MEMBERS,
    LIVE_BUSY_STEPS,
} live_busy_step_t;

typedef enum {
    LIVE_PENDING_FG_NONE = 0,
    LIVE_PENDING_FG_AI,
    LIVE_PENDING_FG_ROOM,
} live_pending_fg_kind_t;

typedef enum {
    LIVE_ROOM_START_ASSIGNED_OR_CREATE = 0,
    LIVE_ROOM_START_ASSIGNED_ONLY,
    LIVE_ROOM_START_INVITE,
    LIVE_ROOM_START_CREATE_OPEN,
    LIVE_ROOM_START_CREATE_PROTECTED,
} live_room_start_mode_t;

typedef struct {
    live_pending_fg_kind_t kind;
    live_lease_t lease;
    uint64_t biz_gen;
    bool room_has_invite;
    bool room_allow_create;
    live_room_start_mode_t room_mode;
    xiaotai_ui_room_invite_t room_invite;
} live_pending_fg_t;

typedef struct {
    bool active;
    uint64_t biz_gen;
    uint64_t book_gen;
    uint16_t index;
    uint8_t action;
} live_pending_dial_t;

typedef enum {
    LIVE_SYS_PENDING_NONE = 0,
    LIVE_SYS_PENDING_REPROVISION,
    LIVE_SYS_PENDING_FACTORY_RESET,
} live_sys_pending_t;

#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
typedef struct {
    uint64_t call, rtc;
    bool muted, off, busy, done, failed, sent_muted, sent_off;
} live_inputs_t;

#endif
typedef enum {
    LIVE_AI_IO_NONE = 0,
    LIVE_CALL_INFO,
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    LIVE_CALL_INPUTS,
#endif
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    LIVE_LOCAL_MEDIA,
#endif
    LIVE_CALL_SUBSCRIBE,
    LIVE_ROOM_COMMAND,
    LIVE_ROOM_LEAVE,
    LIVE_VIEW_SUBSCRIBE,
    LIVE_VIEW_UNSUBSCRIBE,
    LIVE_AI_IO_CONNECT,
    LIVE_AI_IO_HANDSHAKE,
    LIVE_AI_IO_SEND_CMD,
    LIVE_AI_IO_END_AND_STOP,
    LIVE_AI_IO_TOOL_HANDOFF,
    LIVE_CALL_DIAL,
    LIVE_AI_IO_HANDOFF_ROOM,
} live_ai_io_kind_t;

typedef enum {
    LIVE_AI_HANDOFF_NONE = 0,
    LIVE_AI_HANDOFF_DEVICE_CALL,
    LIVE_AI_HANDOFF_WECHAT_CALL,
    LIVE_AI_HANDOFF_ROOM_JOIN,
} live_ai_handoff_kind_t;

typedef struct {
    live_ai_handoff_kind_t kind;
    uint64_t biz_gen;
    uint64_t rtc_gen;
    uint64_t book_gen;
    uint64_t online_gen;
    uint16_t device_index;
    bool video;
    bool has_opaque_ref;
    xiaotai_cloud_service_wechat_ref opaque_ref;
    char wechat_name[65];
    xiaotai_cloud_service_voip_contact wechat_contact;
    char room_code[XIAOTAI_UI_ROOM_CODE_DIGITS + 1U];
    char room_password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];
} live_ai_handoff_t;

/* Contacts beyond the capacity are not kept, only hashes of their names: a call
 * by voice asks instead of dialling a kept contact of the same name. */
#define LIVE_LEFT_OUT_MAX 48U
typedef struct {
    uint16_t count; /* above LIVE_LEFT_OUT_MAX: not all of them are listed */
    uint32_t names[LIVE_LEFT_OUT_MAX];
} live_left_out_t;

typedef struct {
    xiaotai_cloud_service_wechat_ref opaque_ref;
    char id[65];
    char display_name[65];
    bool legacy_first; /* Only the original first row may use first_wechat. */
    bool has_opaque_ref;
    bool video_capable;
} live_wechat_entry_t;

typedef struct {
    live_ai_io_kind_t kind;
    uint64_t biz_gen;
    uint64_t rtc_gen;
    uint64_t online_gen;
    bool wechat, subscribe_video, join, talk, video;
    uint8_t dir;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    bool interrupt;
#endif
    uint32_t word;
    size_t payload_len;
    union {
        uint8_t payload[XIAOTAI_AI_WIRE_REQUEST_MAX];
        struct {
            char peer_id[65];
            char call_room[64];
            bool has_opaque_ref;
            xiaotai_cloud_service_wechat_ref opaque_ref;
            xiaotai_cloud_service_voip_contact wechat_contact;
            char room_code[XIAOTAI_UI_ROOM_CODE_DIGITS + 1U];
            char room_password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];
            char room_session_id[33];
        } handoff;
    };
    xiaotai_cloud_service_session *cs;
    xiaotai_live_cloud_ops_t cops;
} live_ai_io_op_t;

typedef struct {
    char id[65];
    char name[65];
    uint8_t online_known;
    uint8_t online;
} live_device_entry_t;

typedef struct {
    xiaotai_ui_request_t req;
    bool external;
} live_queued_req_t;

/* A cancel or a hangup takes the business slot of the cloud session. A reject has
 * a slot of its own, so neither waits for the other. */
typedef enum { LIVE_NOTICE_END = 0, LIVE_NOTICE_REJECT, LIVE_NOTICE_LANES } live_call_notice_lane_t;

/* A call that is over here, but not yet for the platform. */
typedef struct {
    xiaotai_cloud_service_session *cs;
    xiaotai_err_t (*tell)(xiaotai_cloud_service_session *, const char *);
    int64_t deadline_us;
    char room[64];
    uint8_t lane;
} live_call_notice_t;

/* A device terminal is only a candidate until call_request identifies the room. */
typedef struct {
    uint64_t generation, online_gen;
    char room[64];
    xiaotai_ui_call_reason_t reason;
} live_dial_end_t;

/* A starting action that waits until the last call is out of the way. */
typedef struct {
    live_queued_req_t item;
    uint64_t call_gen;
    int64_t deadline_us;
    uint8_t call_state;
    bool active;
} live_held_start_t;

typedef struct {
    bool registered;
    bool business_installed;
    xiaotai_live_config_t config;
    xiaotai_live_snapshot_fn net_snapshot_fn;
    xiaotai_live_pump_t pump_ops;
    xiaotai_live_assembly_hooks_t assembly;
    xiaotai_cloud_service_session *cloud_session;
    xiaotai_live_cloud_ops_t cloud_ops;
    bool has_cloud_ops;
    xiaotai_live_media_ops_t media_ops;
    bool has_custom_media;
    xiaotai_live_bind_hooks_t bind_hooks;
    xiaotai_live_system_hooks_t system_hooks;
    bool reprovision_in_progress;
    bool system_resetting;

    uint64_t next_gen;
    uint64_t next_rtc_gen;
    uint64_t online_gen;
    uint64_t contacts_refresh;
    bool net_connected;
    bool cloud_online;
    char device_id[65];

    /* Active session tracking (owner serialized). */
    xiaotai_ui_snapshot_t snap;
    xiaotai_ui_settings_view_t settings_view;
    xiaotai_ui_network_view_t network_view;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    live_inputs_t inputs;
    uint64_t queued_mic, queued_camera;
#endif
    xiaotai_ui_wifi_view_t station;
    xiaotai_ui_local_revisions_t local_revisions;
    uint64_t local_media_next;
    bool station_dirty;
    xiaotai_ui_wake_view_t wake;
    xiaotai_ui_observation_view_t observation;
    xiaotai_ui_sound_view_t sound;
    /* One secret slot per station, not one password per normal queue item. */
    bool profile_pending, local_stopping, local_tick_pending;
    xiaotai_ui_wifi_profile_t station_profile;
#endif
    xiaotai_ui_diag_view_t diag_view;
    xiaotai_ui_recent_call_t recent_calls[LIVE_MAX_RECENT_CALLS];
    int64_t bind_deadline_us;
    uint16_t bind_total_s;
    bool bind_expiry_known;
    int64_t reg_boot_us;
    live_device_entry_t devices[LIVE_MAX_DEVICES];
    live_wechat_entry_t wechats[LIVE_MAX_WECHATS];
    uint16_t wechat_entry_count;
    live_left_out_t left_out_devices, left_out_wechats;

    /* Call private state (owner serialized). */
    xiaotai_media_video_capabilities_t caps;
    xiaotai_cloud_service_voip_contact first_wechat;
    bool has_wechat, wechat, confirmed;
    uint8_t guide, call_down, call_orig_video_dir;
    bool call_talked, call_contact_index_valid;
    uint16_t call_contact_index;
    uint16_t voip_video_pull_seq;
    xiaotai_cloud_service_voip_ref voip_ref, last_incoming;
    uint64_t call_online, room_online;
    int64_t assignment_version;
    xiaotai_ui_room_member_t *members; /* Owned snapshot, copied out under the live lock. */
    uint16_t member_count;
    char call_room[64];
    char call_peer_id[65];
    live_dial_end_t dial_ends[LIVE_DIAL_END_CAP];
    uint8_t next_dial_end;
    xiaotai_cloud_service_access_ref call_access_ref;
    bool call_has_access;
    bool peer_answered, peer_confirmed, subscribing, subscribed;
    uint32_t confirm_timer_id;
    uint32_t room_timer_id;
    int64_t room_deadline_us;
    bool join_sent, leaving, mic_pending;
    uint32_t mic_request;
    uint32_t ring_timer_id;
    /* Wi-Fi went away while a device call was ringing. The deadline is 0 once
     * the cloud is online again. */
    uint32_t link_timer_id;
    int64_t link_deadline_us;
    uint32_t answer_timer_id;
    int64_t ring_deadline_us;
    int64_t answer_deadline_us;
    live_lease_t call_lease;
    live_lease_t fg_lease;
    live_lease_t view_media_lease;
    uint64_t call_lease_draining_rtc_gen;
    uint64_t fg_lease_draining_rtc_gen;
    live_pending_fg_t pending_fg;
    live_pending_dial_t pending_dial;
    struct {
        uint64_t generation;
        char peer[65];
        bool video;
    } dial_target;
    bool answer_wait_lease_retry;
    bool voip_access_retry_pending;
    uint64_t voip_access_retry_gen;
    live_busy_wait_t call_access_wait;
    live_busy_wait_t busy[LIVE_BUSY_STEPS];
    uint32_t busy_wait_ms;
    bool mic_queued; /* a talk command is queued or waits for the platform */
    live_sys_pending_t sys_pending;
    int64_t sys_pending_deadline_us;
    uint32_t sys_pending_timer_id;
    xiaotai_video_mode_t call_video_mode;
    xiaotai_video_mode_t view_video_mode;
    bool view_playback_disabled;
    bool view_audio_playback;
    bool view_audio_subscribed;
    bool view_subscribing;
    bool view_unsubscribing;
    bool view_closing;
    bool view_waiting_drain;
    bool view_passive;
    bool view_passive_backoff_on_drain;
    bool view_passive_reconcile_needed;
    uint64_t view_passive_online_gen;
    uint64_t view_passive_backoff_online_gen;
    uint32_t view_passive_retry_timer_id;
    uint64_t view_passive_retry_timer_gen;
    uint64_t view_passive_retry_timer_seq;
    uint32_t view_passive_retry_count;
    xiaotai_err_t view_passive_last_err;
    bool view_teardown_has_diag;
    uint64_t view_teardown_biz_gen;
    xiaotai_media_status_t view_teardown_orig_media;
    xiaotai_err_t view_teardown_sub_err;
    xiaotai_err_t view_teardown_pump_err;
    bool view_sub_done_pending;
    uint64_t view_sub_done_rtc_gen;
    xiaotai_err_t view_sub_done_err;
    bool view_sub_done_unsubscribed;
    bool view_unsub_done_pending;
    uint64_t view_unsub_done_rtc_gen;
    uint64_t call_rtc_gen;
    /* Worker completion slot, consumed once on the owner under live_lock. */
    uint64_t info_ready_rtc;
    uint64_t info_biz_gen;
    uint64_t info_online_gen;
    xiaotai_err_t info_err;
    xiaotai_cloud_service_access_ref info_ref;
    uint64_t fg_rtc_gen;
    uint64_t draining_rtc_gen;
    uint32_t drain_timer_id;
    uint64_t drain_timer_gen;
    uint64_t drain_timer_seq;
    bool room_drain_left;
    bool room_drain_leave;
    xiaotai_cloud_service_link room_drain_link;
    xiaotai_err_t handover_drain_err;
    int64_t call_talk_start_us;
    int64_t ai_start_us;
    int64_t room_start_us;
    int64_t view_start_us;
    bool pump_running;
    uint64_t pump_gen;
    bool handover_defer;
    bool handover_pending;
    uint64_t handover_gen;
    bool media_started;
    uint64_t media_gen;

    /* Private room state (password NEVER placed in snap). */
    xiaotai_cloud_service_room active_room;
    char room_session_id[33];
    bool room_created_locally;
    bool room_preserve_assignment;
    char room_local_password[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U];
    xiaotai_cloud_service_access_ref fg_access_ref;
    bool fg_has_access;
    bool fg_rtc_started;

    /* Private AI 0x2100 protocol state (owner serialized). */
    char ai_role_id[65];
    char ai_request_id[XIAOTAI_AI_WIRE_REQUEST_ID_MAX];
    bool ai_handshake_sent;
    bool ai_handshake_acked;
    bool ai_caption_open;
    bool ai_caption_cut;
    bool ai_round_started;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    int64_t ai_drain_deadline;
    bool ai_await_begin;
    size_t ai_interrupt_size;
    uint8_t ai_interrupt_packet[XIAOTAI_AI_WIRE_REQUEST_MAX];
#endif
    uint32_t ai_connect_timer_id;
    uint64_t ai_connect_timer_gen;
    uint32_t ai_connect_timeout_ms;
    uint32_t ai_handshake_timer_id;
    uint64_t ai_handshake_timer_gen;
    uint32_t ai_handshake_timeout_ms;

    /* Serialized async AI I/O queue and static failure slot (guarded by live_lock). */
    live_ai_io_op_t *ai_io_queue[LIVE_AI_IO_CAP];
    size_t ai_io_head;
    size_t ai_io_count;
    uint8_t ai_io_reserving;
    bool ai_io_starting;
    bool ai_io_running;
    bool ai_io_stopping;
    /* live_session_pending.c, oldest notice first. */
    live_call_notice_t call_notices[LIVE_CALL_NOTICE_CAP];
    uint8_t call_notice_count;
    bool call_notice_running[LIVE_NOTICE_LANES];
    live_held_start_t held_start;
    uint64_t ai_cancel_drain_rtc_gen;
    uint64_t ai_end_stop_rtc_gen;
    bool ai_fail_pending;
    uint64_t ai_fail_biz_gen;
    uint64_t ai_fail_rtc_gen;
    const char *ai_fail_stage;
    xiaotai_err_t ai_fail_err;
    bool ai_fail_stop_rtc;

    /* Private AI voice tool handoff state (guarded by live_lock). */
    live_ai_handoff_t ai_handoff;
    bool ai_handoff_pending;
    bool ai_handoff_done_pending;
    bool ai_handoff_done_queued;
    bool ai_handoff_reply_failed;
    bool ai_handoff_wait_drain;
    bool ai_handoff_remote_ended;
    uint64_t ai_handoff_cancel_biz_gen;
    uint64_t ai_handoff_remote_end_rtc_gen;

    /* Off-owner async target dial/room HTTP completion slot (guarded by live_lock). */
    bool ai_handoff_target_inflight;
    bool ai_handoff_target_done_pending;
    bool ai_handoff_target_done_queued;
    live_ai_handoff_kind_t ai_handoff_target_kind;
    uint64_t ai_handoff_target_biz_gen;
    uint64_t ai_handoff_target_rtc_gen;
    uint64_t ai_handoff_target_online_gen;
    xiaotai_err_t ai_handoff_target_err;
    const char *ai_handoff_target_stage;
    char ai_handoff_target_call_room[64];
    char ai_handoff_target_pending_room_id[65];
    char room_closed_during_join[LIVE_ROOM_CLOSED_TRACK_CAP][65];
    uint8_t room_closed_during_join_count;
    uint64_t room_closed_during_join_gen;
    xiaotai_cloud_service_room ai_handoff_target_room;
    xiaotai_cloud_service_access_ref ai_handoff_target_access_ref;

    /* Bounded nonblocking UI action queue (guarded by s_lock). */
    live_queued_req_t queue[LIVE_QUEUE_CAP];
    size_t q_head;
    size_t q_count;

    /* Monotonic wall-clock anchor synced from assembly/cloud layer (zero port/clock.h dependency in core/desk). */
    bool wall_clock_synced;
    int64_t wall_clock_anchor_unix_s;
    int64_t wall_clock_anchor_mono_us;
} live_state_t;

live_state_t *live_state_ptr(void);
#define g_live (*live_state_ptr())

void live_lock_ensure(void);
void live_lock_acquire(void);
bool live_lock_try_acquire(void);
void live_lock_release(void);

void live_copy_utf8(char *dst, size_t cap, const char *src);
bool live_normalize_contact_name(const char *src, char *dst, size_t cap);
/* Whether a contact left out carries this normalized name. */
bool live_name_left_out(const live_left_out_t *list, const char *normalized);
void live_recompute_actions_locked(void);
void live_publish_locked(void);
bool live_apply_output_owner(unsigned volume, bool muted);
void live_start_rejected_owner(const char *activity, xiaotai_err_t err);
uint64_t live_alloc_gen_locked(void);
uint64_t live_alloc_rtc_gen_locked(uint64_t floor_gen);
const xiaotai_live_media_ops_t *live_media_ops(void);

/* Session/call state machine entry points (live_session.c, called on owner). */
void live_session_dispatch_request(const xiaotai_ui_request_t *req, bool external);
void live_session_on_call_signal(const xiaotai_cloud_service_call_signal *sig);
void live_session_on_rtc_event(const xiaotai_cloud_service_rtc_event *ev);
void live_session_on_rtc_command(const xiaotai_cloud_service_rtc_command_event *ev);
void live_session_on_handover_complete(uint64_t generation, xiaotai_err_t result);
void live_session_on_lease_event(const xiaotai_event_t *event, void *ctx);
void live_session_on_link_lost(void);
void live_session_reset_timers_locked(void);
void live_session_prepare_reset(void);
