// SPDX-License-Identifier: MIT
#pragma once
/* Private assembly and testing interface for core/desk live business.
 * Strictly depends only on frozen cloud_service.h, media_control.h,
 * ui_contract.h, and live_business.h (never cloud_media_bridge.h or
 * media_frame.h). Zero bare externs; A0 live_assembly.h binds via
 * xiaotai_live_set_assembly(). */
/* The foreground input worker and the matching completion events form
 * one optional desk profile. Never allow a half-linked implementation. */
#if (defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI) != \
    (defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO)
#error "In the live desk, XIAOTAI_LIVE_LOCAL_UI and XIAOTAI_LIVE_PACKET_AUDIO must be enabled together"
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/cloud_service.h"
#include "xiaotai/live_business.h"
#include "xiaotai/media_control.h"
#include "xiaotai/ui_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool online;
    uint8_t setup_state; /* xiaotai_ui_setup_state_t */
    char setup_name[33];
    char setup_address[XIAOTAI_UI_SETUP_ADDRESS_MAX];
} xiaotai_live_net_snapshot_t;

typedef xiaotai_err_t (*xiaotai_live_net_snapshot_fn)(xiaotai_live_net_snapshot_t *out, void *ctx);
typedef xiaotai_err_t (*xiaotai_live_pump_start_fn)(uint64_t generation, bool video, void *ctx);
typedef xiaotai_err_t (*xiaotai_live_pump_stop_fn)(uint64_t generation, void *ctx);

/* Clean callback slots for A0 (live_assembly.h): network snapshot and
 * per-generation frame pump start/stop. */
typedef struct {
    xiaotai_live_net_snapshot_fn net_snapshot;
    void *net_ctx;
    xiaotai_live_pump_start_fn pump_start;
    xiaotai_live_pump_stop_fn pump_stop;
    void *pump_ctx;
} xiaotai_live_assembly_hooks_t;

/* Cloud service call table (all types from frozen cloud_service.h). */
typedef struct {
    xiaotai_err_t (*ai_access)(xiaotai_cloud_service_session *s, xiaotai_cloud_service_access *out);
    xiaotai_err_t (*ai_role_id)(xiaotai_cloud_service_session *s, xiaotai_cloud_service_access_ref ref,
                                char *out_role_id, size_t cap);
    xiaotai_err_t (*room_join)(xiaotai_cloud_service_session *s, const char *code, const char *password);
    xiaotai_err_t (*room_assignment)(xiaotai_cloud_service_session *s, xiaotai_cloud_service_room *out);
    xiaotai_err_t (*room_create)(xiaotai_cloud_service_session *s, const char *password);
    xiaotai_err_t (*room_connect)(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_link *link,
                                  xiaotai_cloud_service_access *out);
    xiaotai_err_t (*room_presence)(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_link *link,
                                   xiaotai_cloud_service_state state);
    xiaotai_err_t (*room_leave)(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_room *room);
    xiaotai_err_t (*call_info)(xiaotai_cloud_service_session *s, const char *peer, const char *room,
                               xiaotai_cloud_service_access *out);
    xiaotai_err_t (*call_request)(xiaotai_cloud_service_session *s, const char *peer, bool video,
                                  char *room, size_t cap);
    xiaotai_err_t (*call_reject)(xiaotai_cloud_service_session *s, const char *room);
    xiaotai_err_t (*call_cancel)(xiaotai_cloud_service_session *s, const char *room);
    xiaotai_err_t (*call_hangup)(xiaotai_cloud_service_session *s, const char *room);
    xiaotai_err_t (*rtc_start)(xiaotai_cloud_service_session *s, xiaotai_cloud_service_rtc_mode mode,
                               uint64_t generation);
    xiaotai_err_t (*rtc_connect)(xiaotai_cloud_service_session *s, uint64_t generation,
                                 xiaotai_cloud_service_access_ref ref);
    xiaotai_err_t (*rtc_subscribe_audio)(xiaotai_cloud_service_session *s, uint64_t generation,
                                         uint8_t stream, bool on);
    xiaotai_err_t (*rtc_send_command)(xiaotai_cloud_service_session *s, uint64_t generation,
                                      uint32_t word, const uint8_t *data, size_t size);
    xiaotai_err_t (*voip_call)(
        xiaotai_cloud_service_session *s, const xiaotai_cloud_service_voip_contact *contact,
        uint8_t dir, uint64_t attempt);
    xiaotai_err_t (*wechat_contact_get)(
        xiaotai_cloud_service_session *s, uint16_t index,
        xiaotai_cloud_service_wechat_entry *out);
    xiaotai_err_t (*voip_call_by_ref)(
        xiaotai_cloud_service_session *s, xiaotai_cloud_service_wechat_ref ref,
        uint8_t dir, uint64_t attempt);
    xiaotai_err_t (*voip_access)(
        xiaotai_cloud_service_session *s, xiaotai_cloud_service_voip_ref ref,
        xiaotai_cloud_service_access *out);
    xiaotai_err_t (*voip_reject)(
        xiaotai_cloud_service_session *s, xiaotai_cloud_service_voip_ref ref, uint8_t reason);
    xiaotai_err_t (*voip_cancel)(
        xiaotai_cloud_service_session *s, uint64_t attempt);
    xiaotai_err_t (*rtc_subscribe_video)(
        xiaotai_cloud_service_session *s, uint64_t generation, uint8_t stream, bool on);
    xiaotai_cloud_service_peer_match (*match_peer)(const xiaotai_cloud_service_voip_contact *, const char *);
    xiaotai_err_t (*rtc_send)(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_rtc_request *request);
    xiaotai_err_t (*room_member_read)(
        xiaotai_cloud_service_session *s, uint64_t generation, uint64_t revision,
        uint16_t index, xiaotai_cloud_service_room_member *out);
    xiaotai_err_t (*online_generation)(xiaotai_cloud_service_session *s, uint64_t *out_generation);
} xiaotai_live_cloud_ops_t;

static inline xiaotai_err_t live_reject_invitation(xiaotai_cloud_service_session *s,
                                                    xiaotai_cloud_service_voip_ref ref, uint8_t reason)
{
    const xiaotai_cloud_service_reject_request request = {.invitation = ref, .reason = reason};
    return xiaotai_cloud_service_reject_invitation(s, &request);
}

/* Production cloud table initializer (inline so bare M33 probes that omit
 * net/api/src/cloud_service.c do not pull unresolved cloud symbols). */
static inline xiaotai_live_cloud_ops_t xiaotai_live_cloud_ops_production(void)
{
    return (xiaotai_live_cloud_ops_t){
        .ai_access = xiaotai_cloud_service_ai_access,
        .ai_role_id = xiaotai_cloud_service_ai_role_id,
        .room_join = xiaotai_cloud_service_room_join,
        .room_assignment = xiaotai_cloud_service_room_assignment,
        .room_create = xiaotai_cloud_service_room_create,
        .room_connect = xiaotai_cloud_service_room_connect,
        .room_presence = xiaotai_cloud_service_room_presence,
        .room_leave = xiaotai_cloud_service_room_leave,
        .call_info = xiaotai_cloud_service_call_info,
        .call_request = xiaotai_cloud_service_call_request,
        .call_reject = xiaotai_cloud_service_call_reject,
        .call_cancel = xiaotai_cloud_service_call_cancel,
        .call_hangup = xiaotai_cloud_service_call_hangup,
        .rtc_start = xiaotai_cloud_service_rtc_start,
        .rtc_connect = xiaotai_cloud_service_rtc_connect,
        .rtc_subscribe_audio = xiaotai_cloud_service_rtc_subscribe_audio,
        .rtc_send_command = xiaotai_cloud_service_rtc_send_command,
        .voip_call = xiaotai_cloud_service_voip_call,
        .wechat_contact_get = xiaotai_cloud_service_wechat_contact_get,
        .voip_call_by_ref = xiaotai_cloud_service_voip_call_by_ref,
        .voip_access = xiaotai_cloud_service_voip_access,
        .voip_reject = live_reject_invitation,
        .voip_cancel = xiaotai_cloud_service_voip_cancel,
        .rtc_subscribe_video = xiaotai_cloud_service_rtc_subscribe_video,
        .match_peer = xiaotai_cloud_service_match_peer,
        .rtc_send = xiaotai_cloud_service_rtc_send,
        .room_member_read = xiaotai_cloud_service_room_member_read,
        .online_generation = xiaotai_cloud_service_online_generation,
    };
}

/* Media control table (all types from frozen media_control.h). */
typedef struct {
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    xiaotai_media_status_t (*prepare_audio)(uint64_t, const xiaotai_media_config_t *,
                                             xiaotai_playback_policy_t, xiaotai_h264_profile_t,
                                             xiaotai_media_audio_pair_t);
    xiaotai_media_status_t (*progress)(uint64_t, bool, bool *, uint64_t *);
#endif
    xiaotai_media_status_t (*prepare_profile)(uint64_t generation, const xiaotai_media_config_t *config,
                                              xiaotai_playback_policy_t policy, xiaotai_h264_profile_t profile);
    xiaotai_media_status_t (*start)(uint64_t generation);
    xiaotai_media_status_t (*set_inputs)(uint64_t, bool, xiaotai_media_camera_gate_t);
    xiaotai_media_status_t (*set_capture)(uint64_t generation, bool transmit);
    xiaotai_media_status_t (*flush_playback)(uint64_t generation);
    xiaotai_media_status_t (*request_key)(uint64_t generation);
    xiaotai_media_status_t (*set_output)(unsigned percent, bool muted);
    xiaotai_media_status_t (*get_output)(unsigned *percent, bool *muted);
    xiaotai_media_status_t (*stop)(uint64_t generation, uint32_t drain_ms);
    xiaotai_media_status_t (*prompt_start)(uint64_t, uint32_t, const xiaotai_media_prompt_options_t *);
    xiaotai_media_status_t (*prompt_cancel)(uint64_t);
    xiaotai_media_status_t (*mix_start)(uint64_t, uint64_t, uint32_t, uint32_t);
    xiaotai_media_status_t (*mix_cancel)(uint64_t, uint64_t);
    /* NULL means no confirmed video path. */
    xiaotai_media_status_t (*get_video_capabilities)(
        xiaotai_media_video_capabilities_t *out);
    xiaotai_video_mode_t (*get_preferred_video_mode)(void);
} xiaotai_live_media_ops_t;

/* Production media table initializer binding frozen media_control.h. */
static inline xiaotai_live_media_ops_t xiaotai_live_media_ops_production(void)
{
    return (xiaotai_live_media_ops_t){
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        .prepare_audio = xiaotai_media_prepare_audio_profile,
        .set_inputs = xiaotai_media_set_inputs,
        .progress = xiaotai_media_playback_progress,
#endif
        .prepare_profile = xiaotai_media_prepare_profile,
        .start = xiaotai_media_start,
        .set_capture = xiaotai_media_set_capture,
        .flush_playback = xiaotai_media_flush_playback,
        .request_key = xiaotai_media_request_key,
        .set_output = xiaotai_media_set_output,
        .get_output = xiaotai_media_get_output,
        .stop = xiaotai_media_stop,
        .get_video_capabilities = xiaotai_media_get_video_capabilities,
        .get_preferred_video_mode = xiaotai_media_get_preferred_video_mode,
    };
}

/* Bridge slot connecting local BIND_* actions (including BIND_REPLAY_CODE)
 * to core/cloud live_binding. */
typedef struct {
    xiaotai_err_t (*on_action)(uint8_t action, uint64_t generation, bool from_external, void *ctx);
    void *ctx;
} xiaotai_live_bind_hooks_t;

/* Bridge slot connecting local REPROVISION / FACTORY_RESET / CONTACTS_REFRESH /
 * SETTING_SET actions from L2 core/desk to upper-layer assembly
 * (core/cloud/assembly/live_start.c), so core/desk never includes xiaotai/net.h
 * or xiaotai/identity.h directly. */
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
typedef struct {
    xiaotai_ui_wifi_view_t wifi;
    xiaotai_ui_network_view_t link;
} live_station_t;
#endif
typedef struct {
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    xiaotai_err_t (*station_read)(live_station_t *);
    xiaotai_err_t (*station_row)(uint64_t, uint16_t, xiaotai_ui_wifi_row_t *);
    xiaotai_err_t (*station_submit)(const xiaotai_ui_request_t *, const xiaotai_ui_wifi_profile_t *);
#endif
    xiaotai_err_t (*reprovision)(void *ctx);
    xiaotai_err_t (*factory_reset)(void *ctx);
    xiaotai_err_t (*contacts_refresh)(void *ctx);
    xiaotai_err_t (*on_setting_changed)(xiaotai_ui_setting_key_t key, uint16_t value, void *ctx);
    void *ctx;
} xiaotai_live_system_hooks_t;

/* Diagnostics for #144 rollback error retention and arbitration counters. */
typedef struct {
    uint64_t last_media_failed_generation;
    xiaotai_media_status_t original_media_status;
    xiaotai_media_status_t cleanup_media_status;
    xiaotai_err_t cleanup_cloud_err;
    xiaotai_err_t cleanup_pump_err;
    uint32_t media_failures;
    uint32_t cleanup_errors;
    uint32_t stale_events_discarded;
    uint32_t duplicate_rings_ignored;
    uint32_t handovers_requested;
    uint32_t handovers_completed;
    uint32_t pump_starts;
    uint32_t pump_stops;
} xiaotai_live_diagnostics_t;

void xiaotai_live_wipe(void *data, size_t size);
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
void live_copy_utf8(char *dst, size_t cap, const char *src);
void live_local_station_changed(void);
#endif
void xiaotai_live_reset(void);
void xiaotai_live_set_assembly(const xiaotai_live_assembly_hooks_t *hooks);
void xiaotai_live_set_cloud(xiaotai_cloud_service_session *session, const xiaotai_live_cloud_ops_t *ops);
xiaotai_err_t xiaotai_live_set_book(const xiaotai_cloud_service_contact *items, size_t count,
                                    const xiaotai_cloud_service_contact_stats *stats);
/* A refresh belongs to one uninterrupted online period. Zero means offline. */
uint64_t live_contacts_begin(uint64_t online_gen);
void live_contacts_cancel(void);
xiaotai_err_t live_contacts_commit(uint64_t refresh, const xiaotai_cloud_service_contact *items, size_t count,
                                  const xiaotai_cloud_service_wechat_entry *entries, size_t wx_count);
void live_voip_signal(const xiaotai_cloud_service_voip_signal *sig);
void live_room_signal(const xiaotai_cloud_service_room_signal *sig);

/* Never infer concurrent support from two independent directions, and never
 * select downlink video on a headless board without a display screen. */
static inline void live_video_pair(xiaotai_media_video_capabilities_t caps, bool duplex,
                                   uint8_t *up, uint8_t *down)
{
    *up = *down = 0;
    const bool has_screen = caps.screen_width != 0U && caps.screen_height != 0U;
    const uint8_t order[] = {XIAOTAI_VIDEO_H264, XIAOTAI_VIDEO_MJPEG};
    for (unsigned ui = 0U; ui < 2U; ++ui) {
        const unsigned u = order[ui];
        if (!(caps.up_mask & (1U << u))) continue;
        if (!*up) *up = (uint8_t)u;
        if (!duplex || !has_screen) return;
        for (unsigned vi = 0U; vi < 2U; ++vi) {
            const unsigned v = order[vi];
            if ((caps.down_mask & (1U << v)) &&
                (caps.duplex_mask & (1U << (2U * (u - 1U) + v - 1U)))) {
                *up = (uint8_t)u;
                *down = (uint8_t)v;
                return;
            }
        }
    }
}

/* Stream (live view): uplink only, prefer H.264 over MJPEG. */
static inline uint8_t live_video_stream_up(xiaotai_media_video_capabilities_t caps)
{
    if (caps.up_mask & (1U << XIAOTAI_VIDEO_H264)) return XIAOTAI_VIDEO_H264;
    if (caps.up_mask & (1U << XIAOTAI_VIDEO_MJPEG)) return XIAOTAI_VIDEO_MJPEG;
    return XIAOTAI_VIDEO_OFF;
}

static inline uint8_t live_profile_video(uint8_t mode)
{
    if (mode == XIAOTAI_VIDEO_H264) return XIAOTAI_CLOUD_SERVICE_CODEC_H264;
    if (mode == XIAOTAI_VIDEO_MJPEG) return XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG;
    return XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
}

static inline void live_profile_scenes(xiaotai_cloud_service_profile_fields *out,
                                       xiaotai_media_video_capabilities_t caps)
{
    const bool has_screen = caps.screen_width != 0U && caps.screen_height != 0U;

    const uint8_t stream_up = live_video_stream_up(caps);

    uint8_t voip_up = 0U, voip_down = 0U;
    live_video_pair(caps, true, &voip_up, &voip_down);
    if (!voip_up && has_screen && caps.down_mask) {
        voip_down = (caps.down_mask & (1U << XIAOTAI_VIDEO_H264))
                        ? XIAOTAI_VIDEO_H264
                        : ((caps.down_mask & (1U << XIAOTAI_VIDEO_MJPEG)) ? XIAOTAI_VIDEO_MJPEG : 0U);
    }

    out->stream = (xiaotai_cloud_service_profile_scene){
        .op = XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE,
        .up_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .down_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .up_video = live_profile_video(stream_up),
        .down_video = XIAOTAI_CLOUD_SERVICE_CODEC_NONE,
    };
    out->call = (xiaotai_cloud_service_profile_scene){
        .op = XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE,
        .up_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .down_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .up_video = XIAOTAI_CLOUD_SERVICE_CODEC_NONE,
        .down_video = XIAOTAI_CLOUD_SERVICE_CODEC_NONE,
    };
    out->voip = (xiaotai_cloud_service_profile_scene){
        .op = XIAOTAI_CLOUD_SERVICE_PROFILE_REPLACE,
        .up_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .down_audio = XIAOTAI_CLOUD_SERVICE_CODEC_PCMA,
        .up_video = live_profile_video(voip_up),
        .down_video = live_profile_video(voip_down),
    };
    const bool voip_has_up = out->voip.up_video > XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
    const bool voip_has_down = out->voip.down_video > XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
    /* Report real display dimensions (capped at 640x480) only when downlink
     * video is enabled; otherwise report 1x1 placeholder dimensions so
     * uplink-only and headless VoIP profiles stay compatible without
     * advertising a downlink video target. */
    out->screen_width = voip_has_down ? (caps.screen_width > 640U ? 640U : caps.screen_width) : 1U;
    out->screen_height = voip_has_down ? (caps.screen_height > 480U ? 480U : caps.screen_height) : 1U;

    const xiaotai_cloud_service_video_layout absent = {0};
    const bool stream_has_up = out->stream.up_video > XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
    out->stream_layout = stream_has_up
                             ? (xiaotai_cloud_service_video_layout){
                                   .up_width = caps.up_width,
                                   .up_height = caps.up_height,
                                   .camera_rotation_deg = caps.up_rotation_deg,
                                   .has_video_layout = true,
                                   .has_mirror = true,
                                   .hor_mirror = false,
                                   .vert_mirror = false,
                               }
                             : absent;

    out->call_layout = absent;

    out->voip_layout = (voip_has_up || voip_has_down)
                           ? (xiaotai_cloud_service_video_layout){
                                 .up_width = voip_has_up ? caps.up_width : 0U,
                                 .up_height = voip_has_up ? caps.up_height : 0U,
                                 .camera_rotation_deg = voip_has_up ? caps.up_rotation_deg : 0U,
                                 .has_video_layout = voip_has_up,
                                 .has_mirror = true,
                                 .hor_mirror = false,
                                 .vert_mirror = false,
                                 .has_down_video_rotation = voip_has_down,
                                 .down_video_rotation_deg = 0U,
                                 .video_res_mode = voip_has_down
                                                       ? XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FIT_SCREEN
                                                       : XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_NONE,
                             }
                           : absent;
}

void live_set_video_caps(xiaotai_media_video_capabilities_t caps);
void live_set_view_playback_capable(bool capable);
void xiaotai_live_set_media(const xiaotai_live_media_ops_t *ops);
/* Owner only. Binding voice and call tones share the pipeline's lifetime. */
uint64_t live_next_prompt_generation(void);
void xiaotai_live_set_bind_hooks(const xiaotai_live_bind_hooks_t *hooks);
void xiaotai_live_set_system_hooks(const xiaotai_live_system_hooks_t *hooks);
void xiaotai_live_notify_system_reset_failed(void);

/* Owner-serialized state projection and event injection entry points. */
xiaotai_err_t xiaotai_live_set_online(bool online, uint64_t online_generation);
xiaotai_err_t xiaotai_live_set_resident(bool resident);
xiaotai_err_t xiaotai_live_set_device_id(const char *device_id);
xiaotai_err_t xiaotai_live_set_contacts(const xiaotai_cloud_service_contact *items, size_t count);
xiaotai_err_t xiaotai_live_set_wechat_entries(const xiaotai_cloud_service_wechat_entry *entries, size_t count);
xiaotai_err_t xiaotai_live_set_setup(uint8_t state, const char *ap_name, const char *address);
xiaotai_err_t xiaotai_live_set_binding(const xiaotai_ui_binding_t *binding);
xiaotai_err_t xiaotai_live_set_binding_expiry(const xiaotai_cloud_service_expiry *expiry, uint8_t bind_reason);
const char *live_preference_key(xiaotai_ui_setting_key_t key);
typedef xiaotai_err_t (*live_preference_load_fn)(const char *, int32_t, int32_t *);
xiaotai_err_t live_restore_settings(uint32_t needs, live_preference_load_fn load);
xiaotai_err_t xiaotai_live_set_settings(const xiaotai_ui_settings_view_t *settings);
xiaotai_err_t xiaotai_live_set_network_info(const xiaotai_ui_network_view_t *net);
xiaotai_err_t xiaotai_live_set_wall_clock(bool synced, int64_t unix_ms);
xiaotai_err_t xiaotai_live_set_diag_info(const xiaotai_ui_diag_view_t *diag);
xiaotai_err_t xiaotai_live_set_ai_caption(const char *text, const char *emotion);
xiaotai_err_t xiaotai_live_set_ai_state(uint8_t phase, uint8_t speaker, uint8_t level,
                                        uint32_t duration_ms, bool bump_caption_seq);
xiaotai_err_t xiaotai_live_set_room_metrics(uint64_t room_generation, uint16_t members, const char *talker,
                                            uint32_t up, uint32_t down, uint32_t signal);
xiaotai_err_t xiaotai_live_refresh_net_snapshot(void);
bool xiaotai_live_net_connected(void);
bool xiaotai_live_cloud_online(void);
xiaotai_err_t xiaotai_live_feed_call_signal(const xiaotai_cloud_service_call_signal *signal);
xiaotai_err_t xiaotai_live_feed_rtc_event(const xiaotai_cloud_service_rtc_event *event);
xiaotai_err_t xiaotai_live_feed_rtc_command(const xiaotai_cloud_service_rtc_command_event *event);
xiaotai_err_t xiaotai_live_complete_handover(uint64_t generation, xiaotai_err_t result);
void xiaotai_live_set_handover_defer(bool defer);
void xiaotai_live_set_ai_connect_timeout_ms(uint32_t timeout_ms);
void xiaotai_live_set_ai_handshake_timeout_ms(uint32_t timeout_ms);
xiaotai_err_t xiaotai_live_wait_workers_idle(uint32_t timeout_ms);
void xiaotai_live_get_diagnostics(xiaotai_live_diagnostics_t *out);

/* Internal diagnostics helpers (implemented in live_diagnostics.c). */
void live_diag_reset(void);
void live_diag_record_media_failure(uint64_t generation, xiaotai_media_status_t original,
                                    xiaotai_media_status_t cleanup_media, xiaotai_err_t cleanup_cloud,
                                    xiaotai_err_t cleanup_pump);
void live_diag_count_stale(void);
void live_diag_count_dup_ring(void);
void live_diag_count_handover_req(void);
void live_diag_count_handover_done(void);
void live_diag_count_pump_start(void);
void live_diag_count_pump_stop(void);
void live_diag_snapshot(xiaotai_live_diagnostics_t *out);

#ifdef __cplusplus
}
#endif
