// SPDX-License-Identifier: MIT
#include "xiaotai/app_start.h"
#include "xiaotai/cloud_live.h"
#include "xiaotai/live_provider.h"
#include "xiaotai/identity_provider.h"

/* Storage records, locked helpers and diagnostics stay private. */
enum { first_identity_check, live_choices_t, live_ota_post_locked, xiaotai_live_diagnostics_t };

#ifdef __cplusplus
#include <type_traits>
#define CHECK_TYPE(fn, type) static_assert(std::is_same<decltype(&fn), type>::value, #fn)
#else
#define CHECK_TYPE(fn, type) _Static_assert(_Generic(&fn, type: 1, default: 0), #fn)
#endif

CHECK_TYPE(first_identity_read, xiaotai_err_t (*)(char *, size_t, char *, size_t));
CHECK_TYPE(first_identity_install, xiaotai_err_t (*)(const char *, const char *));
CHECK_TYPE(first_identity_replace, xiaotai_err_t (*)(uint32_t, const char *, const char *));
CHECK_TYPE(first_identity_recover, xiaotai_err_t (*)(void));
CHECK_TYPE(first_identity_hold, xiaotai_err_t (*)(const char *, const char *));
CHECK_TYPE(first_identity_release, void (*)(void));
CHECK_TYPE(live_choices_configure, xiaotai_err_t (*)(void));
CHECK_TYPE(live_contacts_begin, uint64_t (*)(uint64_t));
CHECK_TYPE(live_contacts_cancel, void (*)(void));
CHECK_TYPE(live_contacts_commit, xiaotai_err_t (*)(uint64_t, const xiaotai_cloud_service_contact *, size_t,
                                                 const xiaotai_cloud_service_wechat_entry *, size_t));
CHECK_TYPE(xiaotai_live_cloud_ops_production, xiaotai_live_cloud_ops_t (*)(void));
typedef xiaotai_media_status_t (*bind_camera_fn)(uint64_t, uint32_t *);
typedef xiaotai_media_status_t (*stop_confirmed_fn)(uint64_t);
CHECK_TYPE(xiaotai_media_bind_camera_permit, bind_camera_fn);
CHECK_TYPE(xiaotai_media_camera_stop_confirmed, stop_confirmed_fn);
CHECK_TYPE(*((xiaotai_live_media_ops_t *)0)->bind_camera_permit, bind_camera_fn);
CHECK_TYPE(*((xiaotai_live_media_ops_t *)0)->camera_stop_confirmed, stop_confirmed_fn);
typedef xiaotai_err_t (*commit_camera_fn)(xiaotai_cloud_service_session *, xiaotai_cloud_service_voip_ref, uint64_t, uint32_t *);
CHECK_TYPE(*((xiaotai_live_cloud_ops_t *)0)->try_commit_voip_camera, commit_camera_fn);
#ifdef __cplusplus
#define CHECK_OFFSET static_assert
#else
#define CHECK_OFFSET _Static_assert
#endif
#define FOLLOWS(type, member, previous) \
    CHECK_OFFSET(offsetof(type, member) == offsetof(type, previous) + sizeof(((type *)0)->previous), \
                 #type "." #member " follows " #previous)
FOLLOWS(xiaotai_live_cloud_ops_t, try_commit_voip_camera, online_generation);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
FOLLOWS(xiaotai_live_cloud_ops_t, rtc_query_audio_profile, try_commit_voip_camera);
FOLLOWS(xiaotai_live_cloud_ops_t, ops_version, rtc_query_audio_profile);
#else
FOLLOWS(xiaotai_live_cloud_ops_t, ops_version, try_commit_voip_camera);
#endif
FOLLOWS(xiaotai_live_media_ops_t, bind_camera_permit, get_preferred_video_mode);
FOLLOWS(xiaotai_live_media_ops_t, camera_stop_confirmed, bind_camera_permit);
FOLLOWS(xiaotai_live_media_ops_t, ops_version, camera_stop_confirmed);
#undef FOLLOWS
#undef CHECK_OFFSET
CHECK_TYPE(xiaotai_live_media_ops_production, xiaotai_live_media_ops_t (*)(void));
CHECK_TYPE(live_profile_scenes, void (*)(xiaotai_cloud_service_profile_fields *, xiaotai_media_video_capabilities_t));
CHECK_TYPE(live_ota_start, void (*)(xiaotai_cloud_service_session *, const xiaotai_ota_writer_t *,
                                  const xiaotai_ota_observer_t *, const xiaotai_cloud_ota_query_fields *));
CHECK_TYPE(live_ota_stop, void (*)(void));

CHECK_TYPE(xiaotai_app_run_process, int (*)(const xiaotai_app_process_t *));
CHECK_TYPE(xiaotai_live_station_bind, xiaotai_err_t (*)(const xiaotai_station_service_t *));
CHECK_TYPE(xiaotai_live_start_last_error, xiaotai_err_t (*)(void));
CHECK_TYPE(xiaotai_live_start_reset, void (*)(void));

/* Exercise the process ABI without depending on a private process header. */
void check_process_hooks(const xiaotai_live_foreground_t *ui,
                         int (*foreground)(const void *, void (*)(void)),
                         const void *context, void (*close_station)(void))
{
    const xiaotai_app_process_t hooks = {NULL, true, false, true, foreground, context, close_station};
    ui->layout(hooks.portrait);
    if (ui->await_snapshot() == XIAOTAI_OK) hooks.foreground(hooks.context, ui->tick);
    ui->shutdown();
    hooks.station_close();
}
