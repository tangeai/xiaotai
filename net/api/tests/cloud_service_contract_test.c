// SPDX-License-Identifier: MIT
/* Compile only: standalone C11 and C++17 verification of cloud_service.h
 * multi-WeChat routing (opaque refs, no wx_* leakage) and binding code exp. */
#include "xiaotai/cloud_service.h"
#include "xiaotai/cloud_async.h"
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

/* Binding code expiry contract: carries server exp timestamp and remaining seconds. */
CHECK_FIELD_TYPE(xiaotai_cloud_service_expiry, known, bool);
CHECK_FIELD_TYPE(xiaotai_cloud_service_expiry, remaining_ms, uint32_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_expiry, expires_at_unix_s, int64_t);
CHECK_FIELD_TYPE(xiaotai_cloud_service_expiry, remaining_s, uint32_t);
CHECK(sizeof(xiaotai_cloud_service_expiry) <= 32U, "expiry struct compact");

/* Multi-WeChat routing: opaque handle + display entry with zero wx_* credential fields. */
CHECK(sizeof(xiaotai_cloud_service_wechat_ref) == 16U, "opaque wechat ref matches handle family");
CHECK(sizeof(((xiaotai_cloud_service_wechat_ref *)0)->opaque) == 16U, "opaque[2] uint64_t");
CHECK_FIELD_TYPE(xiaotai_cloud_service_wechat_entry, ref, xiaotai_cloud_service_wechat_ref);
CHECK_FIELD_TYPE(xiaotai_cloud_service_wechat_entry, video_capable, bool);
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

/* Conflicting signatures or missing C linkage must fail in a standalone unit. */
xiaotai_err_t xiaotai_cloud_service_wechat_contact_get(
    xiaotai_cloud_service_session *, uint16_t, xiaotai_cloud_service_wechat_entry *);
xiaotai_err_t xiaotai_cloud_service_voip_call_by_ref(
    xiaotai_cloud_service_session *, xiaotai_cloud_service_wechat_ref, uint8_t, uint64_t);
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

/* Optional queue adapters borrow variable payloads. No codec or transport
 * types in the service headers, and no complete directories on owner stacks. */
CHECK_FIELD_TYPE(xiaotai_cloud_async_job, login, xiaotai_cloud_service_login_fields);
CHECK_FIELD_TYPE(xiaotai_cloud_person, ref, xiaotai_cloud_service_wechat_ref);
CHECK_FIELD_TYPE(xiaotai_cloud_invite, access, xiaotai_cloud_service_access_ref);
CHECK_FIELD_TYPE(xiaotai_cloud_grant_lease, ref, xiaotai_cloud_service_grant_ref);
CHECK_FIELD_TYPE(xiaotai_cloud_async_event, people, const xiaotai_cloud_person *);
CHECK_FIELD_TYPE(xiaotai_cloud_session_message, members, const xiaotai_cloud_session_member *);
CHECK_FIELD_TYPE(xiaotai_cloud_recognition_task, results, const xiaotai_cloud_recognition_result *);
CHECK(sizeof(xiaotai_cloud_async_event) <= 1536U, "contact payload must be separate");
CHECK(sizeof(xiaotai_cloud_link_event) <= 2048U, "room roster must be separate");
CHECK(sizeof(xiaotai_cloud_recognition_event) <= 4096U, "analysis results must be separate");

typedef xiaotai_err_t (*async_submit_fn)(const xiaotai_cloud_async_job *);
typedef bool (*async_next_fn)(xiaotai_cloud_async_event *);
typedef xiaotai_err_t (*link_submit_fn)(const xiaotai_cloud_link_job *);
typedef bool (*link_next_fn)(xiaotai_cloud_link_event *);
typedef void (*recognition_release_fn)(xiaotai_cloud_recognition_event *);
typedef xiaotai_cloud_recognition_event *(*recognition_next_fn)(void);
CHECK_EXPR_TYPE(&xiaotai_cloud_async_submit, async_submit_fn);
CHECK_EXPR_TYPE(&xiaotai_cloud_async_next, async_next_fn);
CHECK_EXPR_TYPE(&xiaotai_cloud_link_submit, link_submit_fn);
CHECK_EXPR_TYPE(&xiaotai_cloud_link_next, link_next_fn);
CHECK_EXPR_TYPE(&xiaotai_cloud_recognition_next, recognition_next_fn);
CHECK_EXPR_TYPE(&xiaotai_cloud_recognition_release, recognition_release_fn);
