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

CHECK(XIAOTAI_UI_CONTRACT_VERSION == 2, "version");
CHECK(XIAOTAI_UI_BIND_CANCEL == 18 && XIAOTAI_UI_ROOM_JOIN_INVITE == 19, "append action IDs");
CHECK(XIAOTAI_UI_WECHAT_AUDIO_DIAL == 20 && XIAOTAI_UI_WECHAT_VIDEO_DIAL == 21 &&
      XIAOTAI_UI_ROOM_SYNC == 22 && XIAOTAI_UI_DEVICE_VIDEO_SENDONLY == 23 &&
      XIAOTAI_UI_DEVICE_VIDEO_SENDRECV == 24, "existing independent action IDs");
CHECK(XIAOTAI_UI_REPROVISION == 25 && XIAOTAI_UI_FACTORY_RESET == 26 &&
      XIAOTAI_UI_ROOM_JOIN_ASSIGNED == 27, "key reprovision/rescue/assigned-room action IDs");
CHECK(XIAOTAI_UI_ROOM_JOIN_INVITE < 64 && XIAOTAI_UI_REPROVISION < 64 &&
      XIAOTAI_UI_FACTORY_RESET < 64 && XIAOTAI_UI_ROOM_JOIN_ASSIGNED < 64, "action mask");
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
      sizeof(((xiaotai_ui_snapshot_t *)0)->actions) == 8 &&
      sizeof(((xiaotai_ui_snapshot_t *)0)->contacts_generation) == 8 &&
      sizeof(xiaotai_ui_snapshot_t) == (ALIGNOF(uint64_t) == 8U ? 504U : 496U),
      "snapshot layout");
CHECK(XIAOTAI_UI_SETUP_ADDRESS_MAX == 48 &&
      sizeof(((xiaotai_ui_snapshot_t *)0)->setup_address) == 48, "setup address");
CHECK(XIAOTAI_UI_SETUP_SAVING == 4 && XIAOTAI_UI_SETUP_SAVE_FAILED == 5 &&
      XIAOTAI_UI_SETUP_DONE == 6, "setup persistence states");
CHECK(sizeof(((xiaotai_ui_snapshot_t *)0)->call.generation) == 8, "call generation");
CHECK(sizeof(((xiaotai_ui_snapshot_t *)0)->binding.code) == 17, "display code");
CHECK(sizeof(((xiaotai_ui_contact_t *)0)->name) == 65, "contact name");
CHECK(sizeof(&xiaotai_ui_post) > 0, "local post");
CHECK(sizeof(&xiaotai_ui_post_external) > 0, "external post");
CHECK(sizeof(&xiaotai_ui_snapshot) > 0, "snapshot");
CHECK(sizeof(&xiaotai_ui_contact) > 0, "contact");
CHECK(sizeof(&xiaotai_ui_find_device) > 0, "device lookup");
CHECK(sizeof(&xiaotai_ui_room_password_local) > 0, "local room password");

/* Conflicting types or missing C linkage must fail in a standalone unit. */
#ifdef __cplusplus
extern "C" {
#endif
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *);
xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *);
xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *);
xiaotai_err_t xiaotai_ui_contact(uint64_t, uint16_t, xiaotai_ui_contact_t *);
xiaotai_err_t xiaotai_ui_find_device(uint64_t, const xiaotai_ui_device_id_t *, uint16_t *);
xiaotai_err_t xiaotai_ui_room_password_local(uint64_t, xiaotai_ui_room_password_t *);
#ifdef __cplusplus
}
#endif
