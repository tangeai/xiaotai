// SPDX-License-Identifier: MIT
/* Compile only: standalone C11 and C++17 verification of cloud_service.h
 * routing, binding, online signals and domain APIs. */
#include "xiaotai/cloud_service.h"
#include "xiaotai/cloud_recognition.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef XIAOTAI_PCMA_RATE_HZ
#error "cloud_service.h must not include standard media frame headers"
#endif

#if defined(XIAOTAI_DISPLAY_SWAP_BYTES) || defined(XIAOTAI_PIXEL_RGB565)
#error "cloud_service.h must not include hal.h"
#endif

#ifdef __cplusplus
#include <string_view>
#define CHECK static_assert
template <typename A, typename B>
struct xiaotai_cs_same_type {
    static constexpr bool value = false;
};
template <typename A>
struct xiaotai_cs_same_type<A, A> {
    static constexpr bool value = true;
};
#define CHECK_FIELD_TYPE(struct_type, field, expected_type) \
    static_assert(xiaotai_cs_same_type<decltype(((struct_type *)0)->field), expected_type>::value, \
                  #struct_type "." #field " type")
#define CHECK_EXPR_TYPE(expr, expected_type) \
    static_assert(xiaotai_cs_same_type<decltype(expr), expected_type>::value, #expr " type")
#else
#define CHECK _Static_assert
#define CHECK_FIELD_TYPE(struct_type, field, expected_type) \
    _Static_assert(_Generic((((struct_type *)0)->field), expected_type: 1, default: 0), \
                   #struct_type "." #field " type")
#define CHECK_EXPR_TYPE(expr, expected_type) \
    _Static_assert(_Generic((expr), expected_type: 1, default: 0), #expr " type")
#endif

CHECK(XIAOTAI_CLOUD_SERVICE_RTC_VIDEO_RX_POOL_DEFAULT == 0, "zero keeps the profile policy");
CHECK(XIAOTAI_CLOUD_SERVICE_RTC_VIDEO_RX_POOL_DISABLED == 1, "explicit local receive opt-out");
CHECK_FIELD_TYPE(xiaotai_cloud_service_session_options, rtc_video_rx_pool, uint8_t);
CHECK(offsetof(xiaotai_cloud_service_session_options, rtc_video_rx_pool) ==
          offsetof(xiaotai_cloud_service_session_options, cleanup_margin_ms) + sizeof(uint32_t),
      "append the local pool policy after the existing options");
#ifdef __cplusplus
constexpr xiaotai_cloud_service_session_options default_session_options{};
CHECK(default_session_options.rtc_video_rx_pool == XIAOTAI_CLOUD_SERVICE_RTC_VIDEO_RX_POOL_DEFAULT,
      "zero-initialized callers keep existing video receive behavior");
#endif

/* Existing subscribers require the exact v5 payload size. */
typedef struct {
    uint64_t generation;
    xiaotai_cloud_service_rtc_state state;
    xiaotai_err_t result;
} rtc_v5_layout;
typedef xiaotai_cloud_service_rtc_event rtc_event;
typedef xiaotai_cloud_service_rtc_ended_event rtc_ended;
CHECK(sizeof(rtc_event) == sizeof(rtc_v5_layout), "RTC v5 size");
CHECK(offsetof(rtc_event, generation) == 0 &&
      offsetof(rtc_event, state) == offsetof(rtc_v5_layout, state) &&
      offsetof(rtc_event, result) == offsetof(rtc_v5_layout, result), "RTC v5 offsets");
CHECK_FIELD_TYPE(rtc_ended, event, rtc_event);
CHECK_FIELD_TYPE(rtc_ended, reason, xiaotai_cloud_service_rtc_end_reason);
CHECK(offsetof(rtc_ended, event) == 0 && offsetof(rtc_ended, reason) == sizeof(rtc_event),
      "ENDED detail preserves the complete event prefix");
CHECK(XIAOTAI_CLOUD_SERVICE_RTC_END_UNKNOWN == 0, "missing detail has no inferred cause");
CHECK(sizeof(xiaotai_cloud_service_access_ref) == 2 * sizeof(uint64_t), "access reference layout");

/* Check declarations before any redeclaration can mask a missing entry point. */
typedef xiaotai_err_t (*ordinary_report_fn)(
    xiaotai_cloud_service_session *, const xiaotai_cloud_service_report_fields *, uint32_t);
typedef xiaotai_err_t (*signed_rebind_fn)(
    xiaotai_cloud_service_session *, const xiaotai_cloud_service_report_fields *, uint32_t, uint32_t);
typedef xiaotai_err_t (*rebind_read_fn)(
    xiaotai_cloud_service_session *, xiaotai_cloud_service_grant_ref, uint32_t,
    xiaotai_cloud_service_identity *, bool *);
CHECK_EXPR_TYPE(&xiaotai_cloud_service_bind_report, ordinary_report_fn);
CHECK_EXPR_TYPE(&xiaotai_cloud_service_rebind_report, signed_rebind_fn);
CHECK_EXPR_TYPE(&xiaotai_cloud_service_rebind_read_identity, rebind_read_fn);
CHECK_FIELD_TYPE(xiaotai_cloud_service_report_fields, identity, const xiaotai_cloud_service_identity *);

/* A reconnect changes the transport generation, not the online service. */
typedef xiaotai_cloud_service_connection connection;
CHECK(sizeof(XIAOTAI_EVENT_CLOUD_SERVICE_UNBIND "") == sizeof("cloud.service.unbind"), "unbind topic");
#ifdef __cplusplus
CHECK(std::string_view(XIAOTAI_EVENT_CLOUD_SERVICE_UNBIND) == "cloud.service.unbind", "catalog route");
#endif
CHECK_FIELD_TYPE(connection, online_generation, uint64_t);
CHECK_FIELD_TYPE(connection, connection_generation, uint64_t);
CHECK(offsetof(connection, online_generation) == 0 &&
      offsetof(connection, connection_generation) == 8 &&
      sizeof(connection) == 16, "only the source generation pair crosses the bus");
CHECK(XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND == 0x7301 &&
      XIAOTAI_CLOUD_SERVICE_ERR_UNBOUND != XIAOTAI_ERR_NOT_FOUND,
      "missing business resources never mean revocation");

/* Binding code expiry contract: carries server exp timestamp and remaining seconds. */
CHECK_FIELD_TYPE(xiaotai_cloud_service_expiry, known, bool);
CHECK_FIELD_TYPE(xiaotai_cloud_service_expiry, remaining_ms, uint32_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_expiry, expires_at_unix_s, int64_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_expiry, remaining_s, uint32_t);
CHECK(sizeof(xiaotai_cloud_service_expiry) <= 32U, "expiry struct compact");

/* A change hint identifies the online session and scope, without contact data. */
typedef xiaotai_cloud_service_contacts_updated contacts_updated;
CHECK(sizeof(XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED "") > 1U, "contacts event topic");
CHECK(XIAOTAI_CLOUD_SERVICE_CONTACTS_ALL == 0 &&
      XIAOTAI_CLOUD_SERVICE_CONTACTS_WECHAT == 1 &&
      XIAOTAI_CLOUD_SERVICE_CONTACTS_DEVICE == 2, "stable contact scopes, default to all");
CHECK_FIELD_TYPE(contacts_updated, online_generation, uint64_t);
CHECK_FIELD_TYPE(contacts_updated, scope, xiaotai_cloud_service_contacts_scope);
CHECK(offsetof(contacts_updated, online_generation) == 0U &&
      offsetof(contacts_updated, scope) == sizeof(uint64_t) &&
      sizeof(contacts_updated) <= 16U, "compact contacts event layout");

/* Multi-WeChat routing: opaque handle + display entry with zero wx_* credential fields. */
CHECK(sizeof(xiaotai_cloud_service_wechat_ref) == 16U, "opaque wechat ref matches handle family");
CHECK(sizeof(((xiaotai_cloud_service_wechat_ref *)0)->opaque) == 16U, "opaque[2] uint64_t");
CHECK_FIELD_TYPE(xiaotai_cloud_service_wechat_entry, ref, xiaotai_cloud_service_wechat_ref);
CHECK_FIELD_TYPE(xiaotai_cloud_service_wechat_entry, video_capable, bool);
CHECK_FIELD_TYPE(xiaotai_cloud_service_wechat_entry, bridge_up, uint8_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_wechat_entry, bridge_down, uint8_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_voip_signal, bridge_up, uint8_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_voip_signal, bridge_down, uint8_t);
CHECK(sizeof(((xiaotai_cloud_service_wechat_entry *)0)->name) == 65U, "display name + NUL");
/* Compact ceiling ensures wx_app_id[65] / wx_model_id[65] / wx_user_openid[65] cannot leak here. */
CHECK(sizeof(xiaotai_cloud_service_wechat_entry) <= 96U, "wechat entry carries no wx_* credentials");

#ifdef __cplusplus
extern "C" {
#endif
typedef xiaotai_err_t (*xiaotai_expected_wechat_contact_get_fn)(
    xiaotai_cloud_service_session *, uint16_t, xiaotai_cloud_service_wechat_entry *);
typedef xiaotai_err_t (*xiaotai_expected_voip_call_by_ref_fn)(
    xiaotai_cloud_service_session *, xiaotai_cloud_service_wechat_ref, uint8_t, uint64_t);
typedef xiaotai_err_t (*xiaotai_expected_bind_code_fn)(
    xiaotai_cloud_service_session *, char *, size_t, xiaotai_cloud_service_expiry *);

typedef xiaotai_err_t (*commit_camera_fn)(
    xiaotai_cloud_service_session *, xiaotai_cloud_service_voip_ref, uint64_t, uint32_t *);
CHECK_EXPR_TYPE(&xiaotai_cloud_service_try_commit_voip_camera, commit_camera_fn);

/* Conflicting signatures or missing C linkage must fail in a standalone unit. */
xiaotai_err_t xiaotai_cloud_service_rebind_report(
    xiaotai_cloud_service_session *, const xiaotai_cloud_service_report_fields *, uint32_t, uint32_t);
xiaotai_err_t xiaotai_cloud_service_rebind_read_identity(
    xiaotai_cloud_service_session *, xiaotai_cloud_service_grant_ref, uint32_t,
    xiaotai_cloud_service_identity *, bool *);
xiaotai_err_t xiaotai_cloud_service_wechat_contact_get(
    xiaotai_cloud_service_session *, uint16_t, xiaotai_cloud_service_wechat_entry *);
xiaotai_err_t xiaotai_cloud_service_voip_call_by_ref(
    xiaotai_cloud_service_session *, xiaotai_cloud_service_wechat_ref, uint8_t, uint64_t);
xiaotai_err_t xiaotai_cloud_service_try_commit_voip_camera(
    xiaotai_cloud_service_session *, xiaotai_cloud_service_voip_ref, uint64_t, uint32_t *);
xiaotai_err_t xiaotai_cloud_service_bind_code(
    xiaotai_cloud_service_session *, char *, size_t, xiaotai_cloud_service_expiry *);
#ifdef __cplusplus
}
#endif

CHECK(sizeof(&xiaotai_cloud_service_wechat_contact_get) > 0, "wechat_contact_get declared");
CHECK(sizeof(&xiaotai_cloud_service_voip_call_by_ref) > 0, "voip_call_by_ref declared");
CHECK(sizeof(&xiaotai_cloud_service_bind_code) > 0, "bind_code declared");
CHECK_EXPR_TYPE(&xiaotai_cloud_service_wechat_contact_get, xiaotai_expected_wechat_contact_get_fn);
CHECK_EXPR_TYPE(&xiaotai_cloud_service_voip_call_by_ref, xiaotai_expected_voip_call_by_ref_fn);
CHECK_EXPR_TYPE(&xiaotai_cloud_service_bind_code, xiaotai_expected_bind_code_fn);

/* VoIP / call downlink video profile layout extensions: zero-init backward compatible. */
CHECK(XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_NONE == 0, "VIDEO_RES_MODE_NONE must be 0");
CHECK(XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FIT_SCREEN == 1, "VIDEO_RES_MODE_FIT_SCREEN must be 1");
CHECK(XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_FILL_SCREEN == 2, "VIDEO_RES_MODE_FILL_SCREEN must be 2");
CHECK((xiaotai_cloud_service_video_res_mode)0 == XIAOTAI_CLOUD_SERVICE_VIDEO_RES_MODE_NONE,
      "zero-init video_res_mode must be NONE");
CHECK_FIELD_TYPE(xiaotai_cloud_service_video_layout, up_width, uint16_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_video_layout, up_height, uint16_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_video_layout, camera_rotation_deg, uint16_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_video_layout, has_video_layout, bool);
CHECK_FIELD_TYPE(xiaotai_cloud_service_video_layout, down_video_rotation_deg, uint16_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_video_layout, has_down_video_rotation, bool);
CHECK_FIELD_TYPE(xiaotai_cloud_service_video_layout, has_mirror, bool);
CHECK_FIELD_TYPE(xiaotai_cloud_service_video_layout, hor_mirror, bool);
CHECK_FIELD_TYPE(xiaotai_cloud_service_video_layout, vert_mirror, bool);
CHECK_FIELD_TYPE(xiaotai_cloud_service_video_layout, video_res_mode, xiaotai_cloud_service_video_res_mode);
CHECK_FIELD_TYPE(xiaotai_cloud_service_profile_fields, stream_layout, xiaotai_cloud_service_video_layout);
CHECK_FIELD_TYPE(xiaotai_cloud_service_profile_fields, call_layout, xiaotai_cloud_service_video_layout);
CHECK_FIELD_TYPE(xiaotai_cloud_service_profile_fields, voip_layout, xiaotai_cloud_service_video_layout);
CHECK_FIELD_TYPE(xiaotai_cloud_service_profile_fields, screen_width, uint16_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_profile_fields, screen_height, uint16_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_profile_fields, build_number, uint32_t);
CHECK(offsetof(xiaotai_cloud_service_video_layout, up_width) == 0U, "existing prefix preserved");
CHECK(offsetof(xiaotai_cloud_service_video_layout, down_video_rotation_deg) >
      offsetof(xiaotai_cloud_service_video_layout, has_video_layout),
      "new layout fields appended after existing prefix");

/* Keep the optional recognition boundary off the handler stack. Require
 * each declaration to exist before checking its C linkage and exact type. */
#define RECOGNITION(name, args) \
    typedef xiaotai_err_t recognition_##name##_fn args; \
    CHECK_EXPR_TYPE(&xiaotai_cloud_recognition_##name, recognition_##name##_fn *); \
    extern recognition_##name##_fn xiaotai_cloud_recognition_##name

CHECK(sizeof(xiaotai_cloud_recognition_id) == 8U, "fixed request key");
CHECK(sizeof(xiaotai_cloud_recognition_query) <= 192U, "bounded query");
CHECK(sizeof(xiaotai_cloud_recognition_info) <= 128U, "summary only");
CHECK(sizeof(xiaotai_cloud_recognition_scheme) <= 224U, "one scheme");
CHECK(sizeof(xiaotai_cloud_recognition_result) <= 320U, "one result");
CHECK(XIAOTAI_RECOGNITION_WAV_BYTES_MAX == 2097152u, "complete WAV response limit");
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_result, speech_sample_rate, uint32_t);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_result, speech_channels, uint32_t);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_result, speech_bytes, uint32_t);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_info, uploaded, size_t);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_query, id, xiaotai_cloud_recognition_id);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_info, id, xiaotai_cloud_recognition_id);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_scheme, mode, xiaotai_cloud_recognition_mode);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_info, state, xiaotai_cloud_recognition_state);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_result, state, xiaotai_cloud_recognition_state);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_result, speech, xiaotai_cloud_recognition_speech);

#ifdef __cplusplus
extern "C" {
#endif
RECOGNITION(open, (xiaotai_cloud_service_session *, const xiaotai_cloud_recognition_query *,
                   xiaotai_cloud_recognition_request **));
RECOGNITION(execute, (xiaotai_cloud_recognition_request *, const void *, size_t, uint32_t));
RECOGNITION(cancel, (xiaotai_cloud_recognition_request *, xiaotai_cloud_recognition_id));
RECOGNITION(progress, (const xiaotai_cloud_recognition_request *, xiaotai_cloud_recognition_id, size_t *));
RECOGNITION(read, (const xiaotai_cloud_recognition_request *, xiaotai_cloud_recognition_info *));
RECOGNITION(scheme_at, (const xiaotai_cloud_recognition_request *, uint32_t, xiaotai_cloud_recognition_scheme *));
RECOGNITION(result_at, (const xiaotai_cloud_recognition_request *, uint32_t, xiaotai_cloud_recognition_result *));
RECOGNITION(read_text, (const xiaotai_cloud_recognition_request *, xiaotai_cloud_recognition_text,
                        uint32_t, uint32_t, char *, size_t, size_t *));
RECOGNITION(take_audio, (xiaotai_cloud_recognition_request *, uint8_t **, size_t *));
RECOGNITION(close, (xiaotai_cloud_recognition_request **));
#ifdef __cplusplus
}
#endif
#undef RECOGNITION

/* Domain APIs must coexist with the original command and invitation APIs. */
typedef xiaotai_cloud_service_rtc_request rtc_request;
typedef xiaotai_cloud_service_rtc_signal rtc_signal;
typedef xiaotai_cloud_service_peer_match peer_match;
typedef xiaotai_cloud_service_reject_request reject_request;
CHECK(XIAOTAI_CLOUD_SERVICE_RTC_ACTION_NONE == 0 &&
      XIAOTAI_CLOUD_SERVICE_RTC_SIGNAL_NONE == 0 &&
      XIAOTAI_CLOUD_SERVICE_REQUEST_UNKNOWN == 0, "zero is inert");
CHECK(sizeof(rtc_signal) <= 96U, "compact RTC signal");
CHECK(sizeof(rtc_request) <= 96U, "compact RTC request");
CHECK(sizeof(reject_request) <= 24U, "compact rejection");
CHECK(sizeof(peer_match) <= 4U, "compact peer match");
CHECK(XIAOTAI_CLOUD_SERVICE_RTC_ACTION_NONE < XIAOTAI_CLOUD_SERVICE_RTC_CONFIRM_CALL &&
      XIAOTAI_CLOUD_SERVICE_RTC_CONFIRM_CALL < XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO &&
      XIAOTAI_CLOUD_SERVICE_RTC_PULL_VIDEO < XIAOTAI_CLOUD_SERVICE_RTC_JOIN_ROOM &&
      XIAOTAI_CLOUD_SERVICE_RTC_JOIN_ROOM < XIAOTAI_CLOUD_SERVICE_RTC_SET_MIC &&
      XIAOTAI_CLOUD_SERVICE_RTC_SET_MIC < XIAOTAI_CLOUD_SERVICE_RTC_LEAVE_ROOM,
      "distinct RTC actions");
CHECK(XIAOTAI_CLOUD_SERVICE_RTC_SIGNAL_NONE < XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED &&
      XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED < XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT &&
      XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT < XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT &&
      XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT < XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED,
      "distinct RTC signals");
CHECK(sizeof(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL) > 1, "signal topic");
CHECK_FIELD_TYPE(rtc_request, generation, uint64_t);
CHECK_FIELD_TYPE(rtc_request, action, xiaotai_cloud_service_rtc_action);
CHECK_FIELD_TYPE(rtc_request, speaking, bool);
CHECK_FIELD_TYPE(rtc_signal, generation, uint64_t);
CHECK_FIELD_TYPE(rtc_signal, kind, xiaotai_cloud_service_rtc_signal_kind);
CHECK_FIELD_TYPE(rtc_signal, result, xiaotai_err_t);
CHECK_FIELD_TYPE(rtc_request, request_id, uint32_t);
CHECK_FIELD_TYPE(rtc_signal, request_id, uint32_t);
CHECK(sizeof(((rtc_request *)0)->room_id) == 64 &&
      sizeof(((rtc_signal *)0)->room_id) == 64, "room capacity including NUL");
CHECK_FIELD_TYPE(peer_match, matches, bool);
CHECK_FIELD_TYPE(peer_match, routable, bool);
CHECK_FIELD_TYPE(reject_request, invitation, xiaotai_cloud_service_voip_ref);
CHECK_FIELD_TYPE(reject_request, reason, xiaotai_cloud_service_voip_reason);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_info, op, xiaotai_cloud_recognition_op);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_info, error, xiaotai_err_t);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_info, http_status, int);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_info, service_code, int);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_info, started, bool);
CHECK(XIAOTAI_CLOUD_SERVICE_REQUEST_UNKNOWN < XIAOTAI_CLOUD_SERVICE_REQUEST_OK &&
      XIAOTAI_CLOUD_SERVICE_REQUEST_OK < XIAOTAI_CLOUD_SERVICE_REQUEST_RETRYABLE &&
      XIAOTAI_CLOUD_SERVICE_REQUEST_RETRYABLE < XIAOTAI_CLOUD_SERVICE_REQUEST_PERMANENT &&
      XIAOTAI_CLOUD_SERVICE_REQUEST_PERMANENT < XIAOTAI_CLOUD_SERVICE_REQUEST_NOT_FOUND &&
      XIAOTAI_CLOUD_SERVICE_REQUEST_NOT_FOUND < XIAOTAI_CLOUD_SERVICE_REQUEST_UNCONFIRMED,
      "distinct request outcomes");
CHECK(XIAOTAI_CLOUD_SERVICE_REQUEST_RETRYABLE != XIAOTAI_CLOUD_SERVICE_REQUEST_PERMANENT &&
      XIAOTAI_CLOUD_SERVICE_REQUEST_NOT_FOUND != XIAOTAI_CLOUD_SERVICE_REQUEST_PERMANENT &&
      XIAOTAI_CLOUD_SERVICE_REQUEST_NOT_FOUND != XIAOTAI_CLOUD_SERVICE_REQUEST_RETRYABLE,
      "missing resources require separate handling");

#ifdef __cplusplus
extern "C" {
#endif
#define DOMAIN_API(name, result, args) \
    typedef result name##_signature args; \
    CHECK_EXPR_TYPE(&name, name##_signature *); \
    extern name##_signature name
DOMAIN_API(xiaotai_cloud_service_connection_snapshot, xiaotai_err_t,
           (xiaotai_cloud_service_session *, connection *));
DOMAIN_API(xiaotai_cloud_service_online_generation, xiaotai_err_t,
           (xiaotai_cloud_service_session *, uint64_t *));
DOMAIN_API(xiaotai_cloud_service_session_login, xiaotai_err_t,
           (xiaotai_cloud_service_session *, const xiaotai_cloud_service_login_fields *, uint32_t));
DOMAIN_API(xiaotai_cloud_service_session_login_with_client_id, xiaotai_err_t,
           (xiaotai_cloud_service_session *, const xiaotai_cloud_service_login_fields *, const char *, uint32_t));
DOMAIN_API(xiaotai_cloud_service_profile, xiaotai_err_t,
           (xiaotai_cloud_service_session *, const xiaotai_cloud_service_profile_fields *));
DOMAIN_API(xiaotai_cloud_service_rtc_send, xiaotai_err_t,
           (xiaotai_cloud_service_session *, const rtc_request *));
DOMAIN_API(xiaotai_cloud_service_reject_invitation, xiaotai_err_t,
           (xiaotai_cloud_service_session *, const reject_request *));
DOMAIN_API(xiaotai_cloud_service_match_peer, peer_match,
           (const xiaotai_cloud_service_voip_contact *, const char *));
DOMAIN_API(xiaotai_cloud_recognition_classify, xiaotai_cloud_service_request_result,
           (xiaotai_cloud_recognition_op, xiaotai_err_t, const xiaotai_cloud_recognition_info *));
DOMAIN_API(xiaotai_cloud_service_rtc_send_command, xiaotai_err_t,
           (xiaotai_cloud_service_session *, uint64_t, uint32_t, const uint8_t *, size_t));
DOMAIN_API(xiaotai_cloud_service_voip_reject, xiaotai_err_t,
           (xiaotai_cloud_service_session *, xiaotai_cloud_service_voip_ref, uint8_t));
#undef DOMAIN_API
#ifdef __cplusplus
}
#endif
