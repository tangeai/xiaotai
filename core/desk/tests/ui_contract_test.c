// SPDX-License-Identifier: MIT
/* Compile only. Both M33 audits discover this unit via core/desk/src. */
#include "xiaotai/ui_contract.h"
#include <stddef.h>

#ifdef __cplusplus
#define CHECK static_assert
#define ALIGNOF alignof
#else
#define CHECK _Static_assert
#define ALIGNOF _Alignof
#endif

CHECK(XIAOTAI_UI_CONTRACT_VERSION == 3U, "version");
CHECK(XIAOTAI_UI_ANSWER == 6 && XIAOTAI_UI_ANSWER_WITH_CAMERA == 1U, "camera consent uses ANSWER value");
CHECK(XIAOTAI_UI_BUSY_REJECT == 11 && XIAOTAI_UI_VIDEO_UNAVAILABLE == 12, "append video end reason");
CHECK(XIAOTAI_UI_BIND_CANCEL == 18 && XIAOTAI_UI_ROOM_JOIN_INVITE == 19, "append action IDs");
CHECK(XIAOTAI_UI_WECHAT_AUDIO_DIAL == 20 && XIAOTAI_UI_WECHAT_VIDEO_DIAL == 21 &&
      XIAOTAI_UI_ROOM_SYNC == 22 && XIAOTAI_UI_DEVICE_VIDEO_SENDONLY == 23 &&
      XIAOTAI_UI_DEVICE_VIDEO_SENDRECV == 24, "existing independent action IDs");
CHECK(XIAOTAI_UI_REPROVISION == 25 && XIAOTAI_UI_FACTORY_RESET == 26 &&
      XIAOTAI_UI_ROOM_JOIN_ASSIGNED == 27, "key reprovision/rescue/assigned-room action IDs");
CHECK(XIAOTAI_UI_ROOM_CREATE_OPEN == 28 &&
      XIAOTAI_UI_ROOM_CREATE_PROTECTED == 29 &&
      XIAOTAI_UI_ROOM_DISCONNECT == 30 &&
      XIAOTAI_UI_CALL_MIC_TOGGLE == 31 &&
      XIAOTAI_UI_CALL_CAMERA_TOGGLE == 32 &&
      XIAOTAI_UI_CALL_VIDEO_ROTATE == 33 &&
      XIAOTAI_UI_BIND_REPLAY_CODE == 34 &&
      XIAOTAI_UI_SETTING_SET == 35 &&
      XIAOTAI_UI_CONTACTS_REFRESH == 36 &&
      XIAOTAI_UI_VIEW_TALKBACK_STOP == 37,
      "companion v3 action IDs 28..37");
CHECK(XIAOTAI_UI_ROOM_JOIN_INVITE < 64 && XIAOTAI_UI_REPROVISION < 64 &&
      XIAOTAI_UI_FACTORY_RESET < 64 && XIAOTAI_UI_ROOM_JOIN_ASSIGNED < 64 &&
      XIAOTAI_UI_VIEW_TALKBACK_STOP < 64, "action mask");
#define UI_ACTION_BIT(a) (UINT64_C(1) << (a))
CHECK(XIAOTAI_UI_OTA_CHECK == 38 && XIAOTAI_UI_OTA_CONFIRM_INSTALL == 39 &&
      XIAOTAI_UI_OTA_CANCEL == 40 && XIAOTAI_UI_OTA_RECHECK == 41,
      "local OTA actions append after v3");
CHECK((UI_ACTION_BIT(XIAOTAI_UI_OTA_CHECK) | UI_ACTION_BIT(XIAOTAI_UI_OTA_CONFIRM_INSTALL) |
       UI_ACTION_BIT(XIAOTAI_UI_OTA_CANCEL) | UI_ACTION_BIT(XIAOTAI_UI_OTA_RECHECK)) ==
      (UINT64_C(15) << 38), "OTA occupies only mask bits 38..41");
#define UI_V3_ACTIONS_OR                                                                              \
    (UI_ACTION_BIT(XIAOTAI_UI_ROOM_CREATE_OPEN) | UI_ACTION_BIT(XIAOTAI_UI_ROOM_CREATE_PROTECTED) |   \
     UI_ACTION_BIT(XIAOTAI_UI_ROOM_DISCONNECT) | UI_ACTION_BIT(XIAOTAI_UI_CALL_MIC_TOGGLE) |          \
     UI_ACTION_BIT(XIAOTAI_UI_CALL_CAMERA_TOGGLE) | UI_ACTION_BIT(XIAOTAI_UI_CALL_VIDEO_ROTATE) |     \
     UI_ACTION_BIT(XIAOTAI_UI_BIND_REPLAY_CODE) | UI_ACTION_BIT(XIAOTAI_UI_SETTING_SET) |             \
     UI_ACTION_BIT(XIAOTAI_UI_CONTACTS_REFRESH) | UI_ACTION_BIT(XIAOTAI_UI_VIEW_TALKBACK_STOP))
#define UI_V3_ACTIONS_SUM                                                                             \
    (UI_ACTION_BIT(XIAOTAI_UI_ROOM_CREATE_OPEN) + UI_ACTION_BIT(XIAOTAI_UI_ROOM_CREATE_PROTECTED) +   \
     UI_ACTION_BIT(XIAOTAI_UI_ROOM_DISCONNECT) + UI_ACTION_BIT(XIAOTAI_UI_CALL_MIC_TOGGLE) +          \
     UI_ACTION_BIT(XIAOTAI_UI_CALL_CAMERA_TOGGLE) + UI_ACTION_BIT(XIAOTAI_UI_CALL_VIDEO_ROTATE) +     \
     UI_ACTION_BIT(XIAOTAI_UI_BIND_REPLAY_CODE) + UI_ACTION_BIT(XIAOTAI_UI_SETTING_SET) +             \
     UI_ACTION_BIT(XIAOTAI_UI_CONTACTS_REFRESH) + UI_ACTION_BIT(XIAOTAI_UI_VIEW_TALKBACK_STOP))
CHECK(UI_V3_ACTIONS_OR == UI_V3_ACTIONS_SUM, "v3 action mask bits pairwise disjoint");
CHECK((UI_V3_ACTIONS_OR & ((UINT64_C(1) << 28) - 1U)) == 0U, "v3 action bits do not collide with v2");
CHECK(((UINT64_C(1) << XIAOTAI_UI_REPROVISION) & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) == 0U &&
      ((UINT64_C(1) << XIAOTAI_UI_REPROVISION) & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) == 0U &&
      ((UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET) & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) == 0U &&
      ((UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN) & (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) == 0U,
      "distinct action mask bits");
CHECK(XIAOTAI_UI_CALL_RINGING == 1 && XIAOTAI_UI_CALL_ANSWERING == 3 &&
      XIAOTAI_UI_CALL_CONNECTING == 4 && XIAOTAI_UI_CALL_TALKING == 5, "call states");
CHECK(XIAOTAI_UI_RING_TIMEOUT != XIAOTAI_UI_ANSWER_TIMEOUT, "separate deadlines");
CHECK(XIAOTAI_UI_BUSY_REJECT != XIAOTAI_UI_LOCAL_HANGUP, "second call");
CHECK(XIAOTAI_UI_BIND_SAVE_FAILED != XIAOTAI_UI_BOUND &&
      XIAOTAI_UI_DELIVERY_UNKNOWN != XIAOTAI_UI_DELIVERY_CONFIRMED, "storage and delivery");
CHECK(XIAOTAI_UI_UNBOUND == 0 && XIAOTAI_UI_BIND_REASON_NONE == 0 &&
      XIAOTAI_UI_BIND_REASON_IDENTITY_MISMATCH == 1 && XIAOTAI_UI_BIND_REASON_MALFORMED_GRANT == 2 &&
      XIAOTAI_UI_BIND_REASON_SUBSCRIPTION_REJECTED == 3 && XIAOTAI_UI_BIND_REASON_EXPIRED == 4 &&
      XIAOTAI_UI_BIND_REASON_NETWORK == 5 && XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND == 6,
      "append remote unbind without changing startup, cancel or failure reasons");
CHECK(offsetof(xiaotai_ui_snapshot_t, bind_reason) == (ALIGNOF(uint64_t) == 8U ? 561U : 553U) &&
      sizeof(((xiaotai_ui_snapshot_t *)0)->bind_reason) == 1, "reuse the v3 reason byte");
CHECK(sizeof(&xiaotai_ui_snapshot) > 0, "snapshot reader declared");
CHECK(XIAOTAI_UI_ROOM_CODE_DIGITS == 6 && XIAOTAI_UI_ROOM_PASSWORD_DIGITS == 4, "room digits");
CHECK(sizeof(xiaotai_ui_room_invite_t) == 12, "copied invitation");
CHECK(sizeof(((xiaotai_ui_request_t *)0)->invite.code) == 7, "terminated code");
CHECK(sizeof(((xiaotai_ui_request_t *)0)->invite.password) == 5, "terminated password");
CHECK(sizeof(((xiaotai_ui_room_password_t *)0)->digits) == 5, "local display");
CHECK(offsetof(xiaotai_ui_request_t, version) == 0 &&
      offsetof(xiaotai_ui_request_t, size) == 2 &&
      offsetof(xiaotai_ui_request_t, action) == 4 &&
      offsetof(xiaotai_ui_request_t, muted) == 5 &&
      offsetof(xiaotai_ui_request_t, value) == 6 &&
      offsetof(xiaotai_ui_request_t, generation) == 8 &&
      offsetof(xiaotai_ui_request_t, invite) == 16 &&
      offsetof(xiaotai_ui_request_t, reserved) == 28 &&
      sizeof(xiaotai_ui_request_t) == 32, "request layout");
CHECK(sizeof(((xiaotai_ui_device_id_t *)0)->text) == 65, "device ID");
CHECK(sizeof(xiaotai_ui_session_t) == 16U, "session layout");
CHECK(sizeof(xiaotai_ui_call_t) == (ALIGNOF(uint64_t) == 8U ? 96U : 92U), "call layout");
CHECK(sizeof(xiaotai_ui_binding_t) == (ALIGNOF(uint64_t) == 8U ? 32U : 28U), "binding layout");
CHECK(offsetof(xiaotai_ui_snapshot_t, version) == 0 &&
      offsetof(xiaotai_ui_snapshot_t, size) == 2 &&
      offsetof(xiaotai_ui_snapshot_t, revision) == 8 &&
      offsetof(xiaotai_ui_snapshot_t, actions) == 16 &&
      offsetof(xiaotai_ui_snapshot_t, contacts_generation) == 24 &&
      offsetof(xiaotai_ui_snapshot_t, settings_revision) == (ALIGNOF(uint64_t) == 8U ? 504U : 496U) &&
      sizeof(((xiaotai_ui_snapshot_t *)0)->actions) == 8 &&
      sizeof(((xiaotai_ui_snapshot_t *)0)->contacts_generation) == 8 &&
      sizeof(xiaotai_ui_snapshot_t) == (ALIGNOF(uint64_t) == 8U ? 584U : 576U) &&
      sizeof(xiaotai_ui_snapshot_t) <= (ALIGNOF(uint64_t) == 8U ? 608U : 600U),
      "snapshot v3 layout and +104B budget");
CHECK(XIAOTAI_UI_SIGNAL_DISCONNECTED == 0xFFU, "disconnected signal sentinel");
CHECK(XIAOTAI_UI_OTA_SNAPSHOT_VERSION == 1U && sizeof(xiaotai_ui_ota_snapshot_t) == 88U &&
      offsetof(xiaotai_ui_ota_snapshot_t, version) == 0 &&
      offsetof(xiaotai_ui_ota_snapshot_t, size) == 2 &&
      offsetof(xiaotai_ui_ota_snapshot_t, stage) == 4 &&
      offsetof(xiaotai_ui_ota_snapshot_t, failure) == 5 &&
      offsetof(xiaotai_ui_ota_snapshot_t, progress_percent) == 6 &&
      offsetof(xiaotai_ui_ota_snapshot_t, revision) == 8 &&
      offsetof(xiaotai_ui_ota_snapshot_t, actions) == 16 &&
      offsetof(xiaotai_ui_ota_snapshot_t, generation) == 24 &&
      offsetof(xiaotai_ui_ota_snapshot_t, current_build_number) == 32 &&
      offsetof(xiaotai_ui_ota_snapshot_t, candidate_build_number) == 36 &&
      offsetof(xiaotai_ui_ota_snapshot_t, current_version) == 40 &&
      offsetof(xiaotai_ui_ota_snapshot_t, candidate_version) == 64,
      "independent OTA v1 layout");
CHECK(sizeof(((xiaotai_ui_ota_snapshot_t *)0)->revision) == 8 &&
      sizeof(((xiaotai_ui_ota_snapshot_t *)0)->actions) == 8 &&
      sizeof(((xiaotai_ui_ota_snapshot_t *)0)->generation) == 8 &&
      sizeof(((xiaotai_ui_ota_snapshot_t *)0)->current_version) == 24 &&
      sizeof(((xiaotai_ui_ota_snapshot_t *)0)->candidate_version) == 24,
      "OTA counters, mask and copied version strings");
CHECK(XIAOTAI_UI_OTA_IDLE == 0 && XIAOTAI_UI_OTA_CHECKING == 1 &&
      XIAOTAI_UI_OTA_NO_UPDATE == 2 && XIAOTAI_UI_OTA_AVAILABLE == 3 &&
      XIAOTAI_UI_OTA_PREPARING == 4 && XIAOTAI_UI_OTA_DOWNLOADING == 5 &&
      XIAOTAI_UI_OTA_VERIFYING == 6 && XIAOTAI_UI_OTA_COMMITTING == 7 &&
      XIAOTAI_UI_OTA_WAIT_REBOOT == 8 && XIAOTAI_UI_OTA_TRIAL == 9 &&
      XIAOTAI_UI_OTA_CONFIRMED == 10 && XIAOTAI_UI_OTA_CANCELLED == 11 &&
      XIAOTAI_UI_OTA_FAILED == 12, "distinct OTA stages including trial vs confirmed");
CHECK(XIAOTAI_UI_OTA_FAILURE_NONE == 0 && XIAOTAI_UI_OTA_FAILURE_BUSY == 1 &&
      XIAOTAI_UI_OTA_FAILURE_OFFLINE == 2 && XIAOTAI_UI_OTA_FAILURE_MISMATCH == 3 &&
      XIAOTAI_UI_OTA_FAILURE_TIMEOUT == 4 && XIAOTAI_UI_OTA_FAILURE_TRANSFER == 5 &&
      XIAOTAI_UI_OTA_FAILURE_WRITE == 6 && XIAOTAI_UI_OTA_FAILURE_VERIFY == 7 &&
      XIAOTAI_UI_OTA_FAILURE_COMMIT == 8 && XIAOTAI_UI_OTA_FAILURE_REBOOT == 9 &&
      XIAOTAI_UI_OTA_FAILURE_ROLLBACK == 10, "distinct OTA failure codes");
CHECK(XIAOTAI_UI_AI_IDLE == 0 && XIAOTAI_UI_AI_LISTENING == 1 &&
      XIAOTAI_UI_AI_THINKING == 2 && XIAOTAI_UI_AI_SPEAKING == 3, "ai phases");
CHECK(XIAOTAI_UI_SPEAKER_NONE == 0 && XIAOTAI_UI_SPEAKER_ASSISTANT == 1 &&
      XIAOTAI_UI_SPEAKER_USER == 2, "caption speakers");
CHECK(XIAOTAI_UI_SETTING_VOLUME == 1 && XIAOTAI_UI_SETTING_HOME_EMOTION == 11 &&
      XIAOTAI_UI_SETTING_HOME_EMOTION < 32, "setting keys fit supported_mask");
CHECK(sizeof(xiaotai_ui_settings_view_t) == 20U &&
      sizeof(xiaotai_ui_network_view_t) == 140U &&
      sizeof(xiaotai_ui_diag_view_t) == 196U &&
      sizeof(xiaotai_ui_wechat_contact_t) == 69U &&
      sizeof(xiaotai_ui_recent_call_t) == 84U,
      "v3 on-demand subview sizes");
CHECK(sizeof(((xiaotai_ui_wechat_contact_t *)0)->name) == 65U, "wechat contact name");
CHECK(sizeof(((xiaotai_ui_recent_call_t *)0)->peer) == 65U, "recent call peer");
CHECK(sizeof(((xiaotai_ui_network_view_t *)0)->ssid) == 33U &&
      sizeof(((xiaotai_ui_network_view_t *)0)->ipv4) == 16U &&
      sizeof(((xiaotai_ui_network_view_t *)0)->mac) == 18U &&
      sizeof(((xiaotai_ui_network_view_t *)0)->service_host) == 65U,
      "network view fields");
CHECK(sizeof(((xiaotai_ui_diag_view_t *)0)->firmware_version) == 24U &&
      sizeof(((xiaotai_ui_diag_view_t *)0)->device_id) == 65U &&
      sizeof(((xiaotai_ui_diag_view_t *)0)->ai_role) == 65U,
      "diag view fields");
CHECK(XIAOTAI_UI_SETUP_ADDRESS_MAX == 48 &&
      sizeof(((xiaotai_ui_snapshot_t *)0)->setup_address) == 48, "setup address");
CHECK(XIAOTAI_UI_SETUP_SAVING == 4 && XIAOTAI_UI_SETUP_SAVE_FAILED == 5 &&
      XIAOTAI_UI_SETUP_DONE == 6, "setup persistence states");
CHECK(sizeof(((xiaotai_ui_snapshot_t *)0)->call.generation) == 8, "call generation");
CHECK(sizeof(((xiaotai_ui_snapshot_t *)0)->binding.code) == 17, "display code");
CHECK(sizeof(((xiaotai_ui_contact_t *)0)->name) == 65, "contact name");
CHECK(XIAOTAI_UI_CONTACT_DEVICE == 0 && XIAOTAI_UI_CONTACT_WECHAT == 1, "contact channels");
CHECK(sizeof(xiaotai_ui_contact_id_t) == 16 && ALIGNOF(xiaotai_ui_contact_id_t) == 1 &&
      offsetof(xiaotai_ui_contact_id_t, opaque) == 0 &&
      sizeof(((xiaotai_ui_contact_id_t *)0)->opaque) == 16, "opaque contact ID without padding");
CHECK(sizeof(xiaotai_ui_contact_t) == 68 && offsetof(xiaotai_ui_contact_t, name) == 2 &&
      offsetof(xiaotai_ui_contact_t, video_dir) == 67 &&
      offsetof(xiaotai_ui_wechat_contact_t, name) == 4 &&
      offsetof(xiaotai_ui_snapshot_t, wechat_contacts_revision) == (ALIGNOF(uint64_t) == 8U ? 528U : 520U),
      "stable IDs do not extend contact rows or move the WeChat revision");
CHECK(sizeof(&xiaotai_ui_contact_id) > 0, "contact ID reader");
CHECK(sizeof(&xiaotai_ui_find_contact) > 0, "contact ID lookup");
CHECK(sizeof(&xiaotai_ui_post) > 0, "local post");
CHECK(sizeof(&xiaotai_ui_post_external) > 0, "external post");
CHECK(sizeof(&xiaotai_ui_snapshot) > 0, "snapshot");
CHECK(sizeof(&xiaotai_ui_ota_snapshot) > 0, "OTA snapshot");
CHECK(sizeof(&xiaotai_ui_contact) > 0, "contact");
CHECK(sizeof(&xiaotai_ui_find_device) > 0, "device lookup");
CHECK(sizeof(&xiaotai_ui_room_password_local) > 0, "local room password");
CHECK(sizeof(&xiaotai_ui_settings_view) > 0, "settings subview");
CHECK(sizeof(&xiaotai_ui_network_view) > 0, "network subview");
CHECK(sizeof(&xiaotai_ui_diag_view) > 0, "diag subview");
CHECK(sizeof(&xiaotai_ui_wechat_contact) > 0, "wechat contact subview");
CHECK(sizeof(&xiaotai_ui_recent_call) > 0, "recent call subview");
CHECK(sizeof(&xiaotai_ui_ringing_call) > 0, "pending incoming call subview");

CHECK(XIAOTAI_UI_AI_INTERRUPT == 42 && XIAOTAI_UI_NETWORK_RETRY == 43 &&
      XIAOTAI_UI_WIFI_SCAN == 44 && XIAOTAI_UI_WIFI_PROFILE == 45 &&
      XIAOTAI_UI_SOUND_CONTROL == 46 && XIAOTAI_UI_OBSERVE == 47 &&
      XIAOTAI_UI_ALERT_ARM == 48 && XIAOTAI_UI_ALERT_DISARM == 49 &&
      XIAOTAI_UI_ALERT_DISARM < 64, "optional controls 42..49");
CHECK(XIAOTAI_UI_SETTING_WAKE_SENSITIVITY == 12 &&
      XIAOTAI_UI_SETTING_WAKE_SENSITIVITY < 32, "wake sensitivity uses the settings mask");
CHECK(XIAOTAI_UI_SOUND_ENABLE == 1 && XIAOTAI_UI_SOUND_COOLDOWN == 2 &&
      XIAOTAI_UI_SOUND_SPEECH == 3 && XIAOTAI_UI_SOUND_REPLAY == 4 &&
      XIAOTAI_UI_SOUND_STOP == 5 && XIAOTAI_UI_SOUND_REFRESH == 6 &&
      XIAOTAI_UI_SOUND_REFRESH < 16, "sound controls fit the subcommand mask");
CHECK(XIAOTAI_UI_WIFI_JOIN == 1 && XIAOTAI_UI_WIFI_FORGET == 3 &&
      XIAOTAI_UI_WIFI_OPEN == 0 && XIAOTAI_UI_WIFI_WEP == 1 &&
      XIAOTAI_UI_WIFI_WPA_PSK == 2 && XIAOTAI_UI_WIFI_WPA2_PSK == 3 &&
      XIAOTAI_UI_WIFI_WPA_WPA2 == 4 && XIAOTAI_UI_WIFI_WPA3 == 5 &&
      XIAOTAI_UI_WIFI_WPA2_WPA3 == 6 && XIAOTAI_UI_WIFI_ENTERPRISE == 7 &&
      XIAOTAI_UI_WIFI_OTHER == 8, "network selection codes");
CHECK(XIAOTAI_UI_OBSERVATION_SLOTS <= 8 && XIAOTAI_UI_SOUND_TEXT_MAX == UINT16_MAX &&
      XIAOTAI_UI_OBSERVE_ERROR == 4 && XIAOTAI_UI_ALERT_AUTH_LOST == 8 &&
      XIAOTAI_UI_SOUND_COOLING == 8 && XIAOTAI_UI_WAKE_STOPPED == 6, "local status codes");
#define CHECK_UI_FIELD(type, field, bytes) CHECK(sizeof(((type *)0)->field) == (bytes), #type "." #field)
CHECK_UI_FIELD(xiaotai_ui_wifi_profile_t, ssid, 33);
CHECK_UI_FIELD(xiaotai_ui_wifi_profile_t, password, 65);
CHECK_UI_FIELD(xiaotai_ui_wifi_view_t, list_revision, 8);
CHECK_UI_FIELD(xiaotai_ui_wifi_view_t, rejected_sequence, 8);
CHECK_UI_FIELD(xiaotai_ui_wifi_view_t, forget_sequence, 8);
CHECK_UI_FIELD(xiaotai_ui_wifi_row_t, ssid, 33);
CHECK_UI_FIELD(xiaotai_ui_wake_view_t, triggered, 8);
CHECK_UI_FIELD(xiaotai_ui_observation_view_t, name, 65);
CHECK_UI_FIELD(xiaotai_ui_sound_view_t, results_revision, 8);
CHECK_UI_FIELD(xiaotai_ui_sound_view_t, remaining, 8);
CHECK_UI_FIELD(xiaotai_ui_sound_result_t, name, 128);
CHECK_UI_FIELD(xiaotai_ui_sound_text_t, next, 2);
CHECK_UI_FIELD(xiaotai_ui_sound_text_t, text, 193);
CHECK_UI_FIELD(xiaotai_ui_wifi_view_t, candidate_security, 1);
CHECK_UI_FIELD(xiaotai_ui_wifi_view_t, scan_sequence, 8);
CHECK_UI_FIELD(xiaotai_ui_wifi_view_t, connect_sequence, 8);
CHECK_UI_FIELD(xiaotai_ui_wifi_row_t, supported, 1);
CHECK_UI_FIELD(xiaotai_ui_observation_slot_t, event_id, 2);
CHECK_UI_FIELD(xiaotai_ui_observation_slot_t, score_milli, 2);
CHECK_UI_FIELD(xiaotai_ui_wake_view_t, sensitivity, 1);
CHECK_UI_FIELD(xiaotai_ui_sound_view_t, controls, 2);
CHECK_UI_FIELD(xiaotai_ui_sound_view_t, options_s, 2 * XIAOTAI_UI_COOLDOWN_OPTIONS);
CHECK_UI_FIELD(xiaotai_ui_sound_result_t, status, 1);
CHECK_UI_FIELD(xiaotai_ui_sound_result_t, speech_status, 1);
CHECK_UI_FIELD(xiaotai_ui_local_revisions_t, wake, 8);
CHECK_UI_FIELD(xiaotai_ui_local_revisions_t, observation, 8);
CHECK_UI_FIELD(xiaotai_ui_local_revisions_t, sound, 8);
#undef CHECK_UI_FIELD

CHECK(sizeof(&xiaotai_ui_post_wifi_local) > 0, "xiaotai_ui_post_wifi_local declared");
CHECK(sizeof(&xiaotai_ui_wifi_view) > 0, "xiaotai_ui_wifi_view declared");
CHECK(sizeof(&xiaotai_ui_wifi_row) > 0, "xiaotai_ui_wifi_row declared");
CHECK(sizeof(&xiaotai_ui_wake_view) > 0, "xiaotai_ui_wake_view declared");
CHECK(sizeof(&xiaotai_ui_observation_view) > 0, "xiaotai_ui_observation_view declared");
CHECK(sizeof(&xiaotai_ui_sound_view) > 0, "xiaotai_ui_sound_view declared");
CHECK(sizeof(&xiaotai_ui_sound_result) > 0, "xiaotai_ui_sound_result declared");
CHECK(sizeof(&xiaotai_ui_sound_text) > 0, "xiaotai_ui_sound_text declared");

/* Conflicting types or missing C linkage must fail in a standalone unit. */
#ifdef __cplusplus
extern "C" {
#endif
xiaotai_err_t xiaotai_ui_local_revisions(xiaotai_ui_local_revisions_t *);
xiaotai_err_t xiaotai_ui_post_wifi_local(const xiaotai_ui_request_t *, const xiaotai_ui_wifi_profile_t *);
xiaotai_err_t xiaotai_ui_wifi_view(uint64_t, xiaotai_ui_wifi_view_t *);
xiaotai_err_t xiaotai_ui_wifi_row(uint64_t, uint16_t, xiaotai_ui_wifi_row_t *);
xiaotai_err_t xiaotai_ui_wake_view(uint64_t, xiaotai_ui_wake_view_t *);
xiaotai_err_t xiaotai_ui_observation_view(uint64_t, xiaotai_ui_observation_view_t *);
xiaotai_err_t xiaotai_ui_sound_view(uint64_t, xiaotai_ui_sound_view_t *);
xiaotai_err_t xiaotai_ui_sound_result(uint64_t, uint16_t, xiaotai_ui_sound_result_t *);
xiaotai_err_t xiaotai_ui_sound_text(uint64_t, uint16_t, uint8_t, uint8_t, uint16_t,
                                    xiaotai_ui_sound_text_t *);
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *);
xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *);
xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *);
xiaotai_err_t xiaotai_ui_ota_snapshot(xiaotai_ui_ota_snapshot_t *);
xiaotai_err_t xiaotai_ui_contact(uint64_t, uint16_t, xiaotai_ui_contact_t *);
xiaotai_err_t xiaotai_ui_contact_id(uint64_t, uint8_t, uint16_t, xiaotai_ui_contact_id_t *);
xiaotai_err_t xiaotai_ui_find_contact(uint64_t, uint8_t, const xiaotai_ui_contact_id_t *, uint16_t *);
xiaotai_err_t xiaotai_ui_find_device(uint64_t, const xiaotai_ui_device_id_t *, uint16_t *);
xiaotai_err_t xiaotai_ui_room_password_local(uint64_t, xiaotai_ui_room_password_t *);
xiaotai_err_t xiaotai_ui_settings_view(uint64_t, xiaotai_ui_settings_view_t *);
xiaotai_err_t xiaotai_ui_network_view(uint64_t, xiaotai_ui_network_view_t *);
xiaotai_err_t xiaotai_ui_diag_view(uint64_t, xiaotai_ui_diag_view_t *);
xiaotai_err_t xiaotai_ui_wechat_contact(uint64_t, uint16_t, xiaotai_ui_wechat_contact_t *);
xiaotai_err_t xiaotai_ui_recent_call(uint64_t, uint16_t, xiaotai_ui_recent_call_t *);
xiaotai_err_t xiaotai_ui_ringing_call(uint64_t, uint16_t, xiaotai_ui_call_t *, uint8_t *);
#ifdef __cplusplus
}
#endif
