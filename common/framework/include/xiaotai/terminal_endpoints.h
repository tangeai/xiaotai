// SPDX-License-Identifier: MIT
#pragma once
/* X-macro catalog shared by the snapshot providers and the interface contract.
 * Read methods copy a published value. Actions submit to the registered owner
 * and return admission status. There is no callback from a provider to the UI.
 * quick_wechat: -ENOENT is a confirmed empty list, -ENODATA requests a refresh
 * without retaining any intent to dial on a later response.
 * room_page_visible(false) pauses media and preserves membership. */
#define XT_FOR_EACH_ENDPOINT(XT_SNAPSHOT, XT_INTENT) \
    XT_INTENT(int, app_recognition_set_cooldown, (unsigned seconds)) \
    XT_INTENT(int, app_recognition_set_speech_enabled, (int enabled)) \
    XT_INTENT(int, app_recognition_replay, (void)) \
    XT_INTENT(void, app_recognition_stop_speech, (void)) \
    XT_INTENT(void, app_recognition_set_page_visible, (int visible)) \
    XT_INTENT(void, app_recognition_refresh, (void)) \
    XT_SNAPSHOT(int, app_recognition_snapshot, (AppRecognitionSnapshot *out)) \
    XT_INTENT(int, app_wakeword_set_sensitivity, (int sensitivity)) \
    XT_SNAPSHOT(void, app_wakeword_snapshot, (AppWakewordSnapshot *out)) \
    XT_SNAPSHOT(void, vision_monitor_snapshot, (VisionMonitorSnapshot *out)) \
    XT_INTENT(void, app_model_request_exit, (void)) \
    XT_SNAPSHOT(void, app_ui_snapshot, (AppUiSnapshot *out)) \
    XT_INTENT(int, app_ui_submit, (const AppUiRequest *request)) \
    XT_INTENT(int, app_model_quick_wechat, (uint64_t owner_epoch)) \
    XT_INTENT(void, app_model_set_room_page_visible, (int visible)) \
    XT_INTENT(int, app_model_set_monitor_enabled, (int enabled)) \
    XT_INTENT(void, app_model_vision_enable, (int enabled)) \
    XT_INTENT(void, app_model_vision_leave, (void)) \
    XT_INTENT(int, app_model_vision_alarm_arm, (const char *id, uint64_t contact_owner_epoch)) \
    XT_INTENT(void, app_model_vision_alarm_disarm, (void)) \
    XT_SNAPSHOT(void, app_model_vision_alarm_snapshot, (AppVisionAlarmSnapshot *out)) \
    XT_SNAPSHOT(int, app_network_snapshot, (XtNetworkSnapshot *out)) \
    XT_INTENT(int, app_network_request_scan, (void)) \
    XT_INTENT(int, app_network_request_connect, (const XtWifiConnectRequest *request)) \
    XT_INTENT(int, app_network_request_saved, (const char *ssid, XtWifiSecurity security)) \
    XT_SNAPSHOT(int, app_network_is_saved, (const char *ssid, XtWifiSecurity security)) \
    XT_INTENT(int, app_network_request_forget, (const char *ssid, XtWifiSecurity security, int allow_current))
