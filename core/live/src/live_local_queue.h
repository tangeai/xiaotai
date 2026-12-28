// SPDX-License-Identifier: MIT
#pragma once
#include "live_session_internal.h"
#include "live_ota.h"

/* Credentials travel separately from the shared queue. Headless builds
 * never reserve a station profile or an input generation. */
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "local.h"
enum { HAS_LOCAL_UI = 1, LAST_SETTING = XIAOTAI_UI_SETTING_WAKE_SENSITIVITY };

typedef xiaotai_ui_wifi_profile_t live_queue_profile_t;

static inline xiaotai_err_t live_check_profile(const xiaotai_ui_request_t *request,
                                                const xiaotai_ui_wifi_profile_t *profile)
{
    if (request->action == XIAOTAI_UI_WIFI_PROFILE) {
        if (!profile || !live_local_profile_valid(request, profile)) return XIAOTAI_ERR_INVALID_ARG;
        if (profile->security == XIAOTAI_UI_WIFI_WEP || profile->security >= XIAOTAI_UI_WIFI_ENTERPRISE)
            return XIAOTAI_ERR_NOT_SUPPORTED;
    } else if (profile) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    return XIAOTAI_OK;
}

static inline xiaotai_err_t live_admit_local_locked(const xiaotai_ui_request_t *request,
                                                     const xiaotai_ui_wifi_profile_t *profile)
{
    if (live_ota_held_locked()) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t err = live_local_target_locked(request, profile);
    if (err == XIAOTAI_OK && profile && g_live_variant.profile_pending) return XIAOTAI_ERR_BUSY;
    return err;
}

static inline void live_store_profile_locked(const xiaotai_ui_wifi_profile_t *profile)
{
    if (!profile) return;
    g_live_variant.station_profile = *profile;
    g_live_variant.profile_pending = true;
}

static inline void live_clear_profile_locked(void)
{
    xiaotai_live_wipe(&g_live_variant.station_profile, sizeof g_live_variant.station_profile);
    g_live_variant.profile_pending = false;
}

static inline void live_take_profile_locked(uint8_t action, live_queue_profile_t *profile)
{
    if (action != XIAOTAI_UI_WIFI_PROFILE) return;
    *profile = g_live_variant.station_profile;
    live_clear_profile_locked();
}

/* Reserve one control on admission, including the interval before dispatch.
 * The independent hardware target takes over when the owner consumes it. */
static inline uint64_t *queued_input_locked(uint8_t action)
{
    if (action == XIAOTAI_UI_CALL_MIC_TOGGLE) return &g_live_variant.queued_mic;
    if (action == XIAOTAI_UI_CALL_CAMERA_TOGGLE) return &g_live_variant.queued_camera;
    return NULL;
}

static inline void live_finish_input_owner(const xiaotai_ui_request_t *req)
{
    if (req->action != XIAOTAI_UI_CALL_MIC_TOGGLE && req->action != XIAOTAI_UI_CALL_CAMERA_TOGGLE) return;
    live_lock_acquire();
    uint64_t *slot = queued_input_locked(req->action);
    if (slot && *slot == req->generation) {
        *slot = 0;
        live_publish_locked();
    }
    live_lock_release();
}
#else
enum { HAS_LOCAL_UI = 0, LAST_SETTING = XIAOTAI_UI_SETTING_HOME_EMOTION };
typedef uint8_t live_queue_profile_t;

static inline xiaotai_err_t live_local_validate(const xiaotai_ui_request_t *req)
{
    (void)req;
    return XIAOTAI_ERR_INVALID_ARG;
}
static inline xiaotai_err_t live_local_target_locked(const xiaotai_ui_request_t *req,
                                                      const live_queue_profile_t *profile)
{
    (void)req;
    (void)profile;
    return XIAOTAI_ERR_INVALID_ARG;
}
static inline void live_local_dispatch_owner(const xiaotai_ui_request_t *req,
                                             const live_queue_profile_t *profile)
{
    (void)req;
    (void)profile;
}

static inline xiaotai_err_t live_check_profile(const xiaotai_ui_request_t *request,
                                                const xiaotai_ui_wifi_profile_t *profile)
{
    (void)request;
    (void)profile;
    return XIAOTAI_OK;
}
static inline xiaotai_err_t live_admit_local_locked(const xiaotai_ui_request_t *request,
                                                     const xiaotai_ui_wifi_profile_t *profile)
{
    (void)request;
    (void)profile;
    return XIAOTAI_ERR_INVALID_ARG;
}
static inline void live_store_profile_locked(const xiaotai_ui_wifi_profile_t *profile) { (void)profile; }
static inline void live_clear_profile_locked(void) {}
static inline void live_take_profile_locked(uint8_t action, live_queue_profile_t *profile)
{
    (void)action;
    (void)profile;
}
static inline uint64_t *queued_input_locked(uint8_t action) { (void)action; return NULL; }
static inline void live_finish_input_owner(const xiaotai_ui_request_t *req) { (void)req; }
#endif

static inline void live_reserve_input_locked(const xiaotai_ui_request_t *req)
{
    uint64_t *slot = queued_input_locked(req->action);
    if (!slot) return;
    *slot = req->generation;
    live_publish_locked();
}
