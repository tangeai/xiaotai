// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/cloud_ota.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/codec.h"
#include "xiaotai/media_control.h"
#include "xiaotai/ota_writer.h"
#include "xiaotai/ui_contract.h"

#if (defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI) != \
    (defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO)
#error "In the live desk, XIAOTAI_LIVE_LOCAL_UI and XIAOTAI_LIVE_PACKET_AUDIO must be enabled together"
#endif
#ifdef __cplusplus
extern "C" {
#endif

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
    /* 与 cloud_service 同名裁决同约定。缺失时不支持可撤销许可的上行启动。
     * 新增回调使 ops_version 后移，提供方、消费者及静态库须一起重编。 */
    xiaotai_err_t (*try_commit_voip_camera)(
        xiaotai_cloud_service_session *s,
        xiaotai_cloud_service_voip_ref invitation, uint64_t rtc_generation, uint32_t *permit);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    /* 可选，NULL 保持既有选型。与 xiaotai_cloud_media_bridge_query_audio_profile 同约定，
     * 在绑定工作线程串行、只读、非阻塞查询，不占用绑定机会，不开启上行。
     * 只取当前会话本代实际 READY 时发布的有效快照。终止批次补发的 READY /
     * CONNECTED 不恢复准入。成功按值返回同代固定的首选组合，不代表已绑定。
     * 空指针或零代次返回 INVALID_ARG。非当前会话或代次、未启动、已取消、
     * 已终止或排空中返回 INVALID_STATE，优先于未就绪的 BUSY。快照对两种
     * 候选均不支持时返回 NOT_SUPPORTED，不得降级。失败清零可写输出。
     * 开启包音频时 ops_version 后移，提供方、消费方、测试替身和静态库须用
     * 相同配置同步清洁重编，不可混用新旧二进制。 */
    xiaotai_err_t (*rtc_query_audio_profile)(xiaotai_cloud_service_session *s, uint64_t generation,
                                             xiaotai_media_audio_pair_t *out_formats);
#endif
    xiaotai_ops_version_t ops_version;
} xiaotai_live_cloud_ops_t;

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
    /* Same borrowing and stop barrier as media_control. Both required
     * for revocable camera access. Rebuild both sides of this table. */
    xiaotai_media_status_t (*bind_camera_permit)(uint64_t generation, uint32_t *permit);
    xiaotai_media_status_t (*camera_stop_confirmed)(uint64_t generation);
    xiaotai_ops_version_t ops_version;
} xiaotai_live_media_ops_t;

/* Bridge slot connecting local BIND_* actions (including BIND_REPLAY_CODE)
 * to core/cloud live_binding. */
typedef struct {
    xiaotai_err_t (*on_action)(uint8_t action, uint64_t generation, bool from_external, void *ctx);
    void *ctx;
} xiaotai_live_bind_hooks_t;

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
typedef struct {
    xiaotai_ui_wifi_view_t wifi;
    xiaotai_ui_network_view_t link;
} live_station_t;
#endif
/* Local business requests, independent of media asset IDs and UI state. */
typedef enum {
    XIAOTAI_LIVE_GUIDE_NONE = 0, /* no request */
    XIAOTAI_LIVE_GUIDE_WECHAT_AUTHORIZATION = 1,
    XIAOTAI_LIVE_GUIDE_CANCEL = 2,
    XIAOTAI_LIVE_GUIDE_AP_PROVISIONING = 3
} xiaotai_live_guide_action_t;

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

    /* Optional, NULL disables requests and cancellations. Zero-initialize
     * before installation. Rebuild both sides: the prefix is unchanged,
     * but this table is copied by value and has no size negotiation.
     *
     * [owner] Invoke outside locks. Return promptly without blocking,
     * waiting for playback or reentering live. action (above) and request_id
     * are values. Borrow ctx only during the call. Copy any queued work.
     *
     * One WECHAT_AUTHORIZATION for each eligible explicit idle WeChat
     * audio dial with a confirmed empty WeChat list. Never derive requests
     * from snapshot revisions or guide transitions. No requests offline,
     * while busy, during a session or for stale, partial or refreshing
     * books. Each request has a fresh, strictly increasing nonzero ID.
     * Do not reuse IDs across resets. No retries or implicit replays.
     *
     * AP_PROVISIONING is independent of WeChat eligibility and network
     * connectivity. Only when enabled by product configuration, on devices
     * with or without a display, the serialized business control path
     * issues one request when the AP first becomes ready in each round.
     * Never derive it from UI snapshot revisions. Immediately CANCEL the
     * admitted request on credential submission or exit from provisioning.
     *
     * OK acknowledges admission only. BUSY, NOT_SUPPORTED (unavailable),
     * NOT_ALLOWED (policy) and other errors drop the request. A repeated
     * or older start returns INVALID_STATE without restarting. Zero ID,
     * NONE or an unknown action returns INVALID_ARG.
     *
     * CANCEL names an admitted request by its original ID. Invalidate it
     * before replacement, preemption or teardown. Repeated or stale
     * cancellation returns OK. Neither cancellation nor late completion
     * may affect a different request or another owner's output. */
    xiaotai_err_t (*on_local_guide)(uint8_t action, uint64_t request_id, void *ctx);
} xiaotai_live_system_hooks_t;

/* The owner installs production tables before starting workers. Tables
 * are copied. Keep the session and callback contexts alive until drained. */
xiaotai_live_cloud_ops_t xiaotai_live_cloud_ops_production(void);
xiaotai_live_media_ops_t xiaotai_live_media_ops_production(void);
void live_profile_scenes(xiaotai_cloud_service_profile_fields *out, xiaotai_media_video_capabilities_t caps);
void xiaotai_live_set_cloud(xiaotai_cloud_service_session *session, const xiaotai_live_cloud_ops_t *ops);
void xiaotai_live_set_media(const xiaotai_live_media_ops_t *ops);
void xiaotai_live_set_bind_hooks(const xiaotai_live_bind_hooks_t *hooks);
void xiaotai_live_set_system_hooks(const xiaotai_live_system_hooks_t *hooks);
xiaotai_err_t xiaotai_live_wait_workers_idle(uint32_t timeout_ms);
void xiaotai_live_reset(void);
void xiaotai_live_wipe(void *data, size_t size);

/* The online worker commits only the current nonzero ticket. A new begin,
 * cancellation or disconnect invalidates the previous ticket. */
uint64_t live_contacts_begin(uint64_t online_gen);
void live_contacts_cancel(void);
xiaotai_err_t live_contacts_commit(uint64_t refresh, const xiaotai_cloud_service_contact *items, size_t count,
                                  const xiaotai_cloud_service_wechat_entry *entries, size_t entry_count);

/* Serialize signal delivery and view updates on the business owner. */
void live_voip_signal(const xiaotai_cloud_service_voip_signal *sig);
void live_room_signal(const xiaotai_cloud_service_room_signal *sig);

void live_set_video_caps(xiaotai_media_video_capabilities_t caps);
void live_set_view_playback_capable(bool capable);
/* Owner only. Binding voice and call tones share the pipeline's lifetime. */
uint64_t live_next_prompt_generation(void);
void xiaotai_live_notify_system_reset_failed(void);
xiaotai_err_t xiaotai_live_set_online(bool online, uint64_t online_generation);
xiaotai_err_t xiaotai_live_set_resident(bool resident);
xiaotai_err_t xiaotai_live_set_device_id(const char *device_id);
xiaotai_err_t xiaotai_live_set_binding(const xiaotai_ui_binding_t *binding);
xiaotai_err_t xiaotai_live_set_binding_expiry(const xiaotai_cloud_service_expiry *expiry, uint8_t bind_reason);
xiaotai_err_t xiaotai_live_set_network_info(const xiaotai_ui_network_view_t *net);
xiaotai_err_t xiaotai_live_set_wall_clock(bool synced, int64_t unix_ms);
xiaotai_err_t xiaotai_live_set_diag_info(const xiaotai_ui_diag_view_t *diag);
xiaotai_err_t xiaotai_live_refresh_net_snapshot(void);
bool xiaotai_live_cloud_online(void);
xiaotai_err_t xiaotai_live_feed_call_signal(const xiaotai_cloud_service_call_signal *signal);
xiaotai_err_t xiaotai_live_feed_rtc_event(const xiaotai_cloud_service_rtc_event *event);
xiaotai_err_t xiaotai_live_feed_rtc_command(const xiaotai_cloud_service_rtc_command_event *event);

const char *live_preference_key(xiaotai_ui_setting_key_t key);
typedef xiaotai_err_t (*live_preference_load_fn)(const char *, int32_t, int32_t *);
xiaotai_err_t live_restore_settings(uint32_t needs, live_preference_load_fn load);
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
void live_local_station_changed(void);
#endif

/* The assembly lends its session until stop has drained the workers. */
void live_ota_start(xiaotai_cloud_service_session *session, const xiaotai_ota_writer_t *writer,
                    const xiaotai_ota_observer_t *observer,
                    const xiaotai_cloud_ota_query_fields *local);
void live_ota_stop(void);

#ifdef __cplusplus
}
#endif
