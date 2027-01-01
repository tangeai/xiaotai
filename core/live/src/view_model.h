// SPDX-License-Identifier: MIT
#pragma once

#include "call_sm.h"
#include "../../internal/room_sm.h"
#include "live_internal.h"
#include "xiaotai/cloud_ai_wire.h"

#define LIVE_MAX_RECENT_CALLS 16U

typedef struct {
    xiaotai_ui_recent_call_t row;
    char id[65]; /* Private, scoped by row.is_wechat. Never part of the UI copy. */
} live_recent_call_t;

/* One projection per live runtime. Credentials, requests and session ownership
 * stay in business storage. The live lock covers all objects in the same epoch. */
typedef struct {
    xiaotai_ui_snapshot_t snap;
    xiaotai_ui_settings_view_t settings_view;
    xiaotai_ui_network_view_t network_view;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    xiaotai_ui_wifi_view_t station;
    xiaotai_ui_local_revisions_t local_revisions;
    bool station_dirty;
    xiaotai_ui_wake_view_t wake;
    xiaotai_ui_observation_view_t observation;
    xiaotai_ui_sound_view_t sound;
#endif
    xiaotai_ui_diag_view_t diag_view;
    live_recent_call_t recent_calls[LIVE_MAX_RECENT_CALLS];
    int64_t bind_deadline_us;
    uint16_t bind_total_s;
    bool bind_expiry_known;
    int64_t reg_boot_us;
    bool ai_caption_open;
    bool ai_caption_cut;
    bool wall_clock_synced;
    int64_t wall_clock_anchor_unix_s;
    int64_t wall_clock_anchor_mono_us;
} live_view_model_t;

/* Borrow only while holding the live lock. Setters run under that same lock
 * and leave publication to the caller except for station updates. */
const live_view_model_t *live_view_locked(void);
const xiaotai_ui_snapshot_t *live_snap_locked(void);

/* Caller holds the live lock through both view and business state wipes. */
void live_view_reset_locked(void);
void live_view_init_locked(void);
void live_view_build_locked(xiaotai_ui_snapshot_t *copy);
void live_view_output_locked(xiaotai_media_status_t status, unsigned volume, bool muted);
void live_view_clear_book_locked(void);
void live_view_refresh_book_locked(void);
void live_view_cloud_locked(bool cloud_ok);
bool live_view_setup_locked(uint8_t state, const char *ap_name, const char *address, uint8_t fault);
void live_view_rebind_recent_locked(void);
void live_view_record_locked(const xiaotai_ui_recent_call_t *entry, const char *id);
void live_view_finish_caption_locked(void);
void live_view_clear_caption_locked(void);
bool live_view_caption_locked(const xiaotai_cloud_ai_caption *msg);
void live_view_setting_locked(xiaotai_ui_setting_key_t key, uint16_t val);
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
void live_view_station_dirty_locked(void);
void live_view_station_locked(live_station_t *p);
void live_view_station_result_locked(xiaotai_err_t result);
void live_view_set_observation_locked(const xiaotai_ui_observation_view_t *value);
void live_view_set_wake_locked(const xiaotai_ui_wake_view_t *value);
void live_view_set_sound_locked(const xiaotai_ui_sound_view_t *value);
void live_view_revoke_locked(void);
void live_view_disable_wake_locked(void);
void live_view_init_local_locked(uint8_t brightness, int level, uint8_t sensitivity, uint16_t milli);
#endif

void live_view_set_actions_locked(uint64_t actions);
void live_view_dial_locked(uint64_t generation, bool video, bool wechat);
void live_view_ring_locked(uint64_t generation, uint8_t video, bool wechat);
void live_view_dial_failed_locked(uint64_t generation);
void live_view_clear_room_metrics_locked(void);
void live_view_set_call_locked(const xiaotai_ui_call_t *call);
void live_view_set_room_code_locked(const char *text);
void live_view_set_peer_locked(const char *text);
void live_view_restore_room_code_locked(const char *code);
void live_view_clear_room_code_locked(void);
void live_view_clear_talker_locked(void);
void live_view_count_last_failures_locked(void);
void live_view_count_rounds_locked(void);
void live_view_count_busy_rejects_locked(void);
void live_view_set_ai_elapsed_s_locked(uint32_t value);
void live_view_set_ai_generation_locked(uint64_t value);
void live_view_set_ai_state_locked(uint8_t value);
void live_view_ai_start_error_locked(xiaotai_ui_ai_start_error_t reason);
void live_view_ai_start_contended(void);
void live_view_set_ai_level_locked(uint8_t value);
void live_view_set_ai_phase_locked(uint8_t value);
void live_view_set_ai_speaker_locked(uint8_t value);
void live_view_set_call_cloud_connected_locked(uint8_t value);
void live_view_set_call_end_reason_locked(uint8_t value);
void live_view_set_call_media_ready_locked(uint8_t value);
void live_view_set_call_previous_released_locked(uint8_t value);
void live_view_set_call_ringing_locked(uint8_t value);
void live_view_set_call_second_reason_locked(uint8_t value);
bool live_view_call_step_locked(live_call_event_t event);
void live_view_set_call_talking_s_locked(uint32_t value);
void live_view_set_call_video_locked(uint8_t value);
void live_view_set_call_camera_off_locked(uint8_t value);
void live_view_set_call_is_wechat_locked(uint8_t value);
void live_view_set_call_mic_muted_locked(uint8_t value);
void live_view_agree_video_locked(uint8_t dir);
void live_view_set_call_video_dir_locked(uint8_t value);
void live_view_set_call_video_rotation_locked(uint8_t value);
void live_view_set_device_count_locked(uint16_t value);
void live_view_set_no_memory_locked(uint8_t value);
void live_view_set_online_locked(uint8_t value);
void live_view_set_ptt_locked(uint8_t value);
void live_view_set_resident_locked(uint8_t value);
void live_view_set_room_elapsed_s_locked(uint32_t value);
void live_view_set_room_generation_locked(uint64_t value);
bool live_view_room_step_locked(live_room_event_t event);

/* The key replay seeds an active room without a transport. Use the same
 * transitions so a later teardown also returns the snapshot to idle. */
static inline void live_view_set_room_state_locked(uint8_t value)
{
    if (value == XIAOTAI_UI_SESSION_IDLE) {
        (void)live_view_room_step_locked(ROOM_END);
        return;
    }
    if (value != XIAOTAI_UI_SESSION_CONNECTING && value != XIAOTAI_UI_SESSION_ACTIVE) return;
    if (live_snap_locked()->room.state == XIAOTAI_UI_SESSION_IDLE)
        (void)live_view_room_step_locked(ROOM_START);
    if (value == XIAOTAI_UI_SESSION_ACTIVE && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING) {
        (void)live_view_room_step_locked(ROOM_SEND_JOIN);
        (void)live_view_room_step_locked(ROOM_MEDIA_READY);
    }
}

void live_view_set_room_created_locally_locked(uint8_t value);
void live_view_set_room_error_locked(uint8_t value);
void live_view_set_room_has_password_locked(uint8_t value);
void live_view_set_room_members_locked(uint16_t value);
void live_view_set_view_elapsed_s_locked(uint32_t value);
void live_view_set_view_generation_locked(uint64_t value);
void live_view_set_view_state_locked(uint8_t value);
void live_view_set_view_talkback_locked(uint8_t value);
void live_view_set_view_video_locked(uint8_t value);
void live_view_set_wechat_count_locked(uint16_t value);
