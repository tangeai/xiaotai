// SPDX-License-Identifier: MIT
#pragma once

#include "../include/xiaotai/live_provider.h"

bool live_ota_held_locked(void);
#if defined(XIAOTAI_DESK_OTA) && XIAOTAI_DESK_OTA
bool live_ota_borrowed_locked(void);
void live_ota_session_locked(xiaotai_cloud_service_session *session);
#else
static inline bool live_ota_borrowed_locked(void) { return false; }
static inline void live_ota_session_locked(xiaotai_cloud_service_session *session) { (void)session; }
#endif
xiaotai_err_t live_ota_post_locked(const xiaotai_ui_request_t *req);
