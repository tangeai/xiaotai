// SPDX-License-Identifier: MIT
/* Compile only. Both M33 audits discover this unit via core/desk/src. */
#include "xiaotai/ui_contract.h"

#ifdef __cplusplus
#define CHECK static_assert
#else
#define CHECK _Static_assert
#endif

CHECK(XIAOTAI_UI_CONTRACT_VERSION == 1, "version");
CHECK(XIAOTAI_UI_BIND_CANCEL < 64, "action mask");
CHECK(XIAOTAI_UI_CALL_RINGING == 1 && XIAOTAI_UI_CALL_ANSWERING == 3 &&
      XIAOTAI_UI_CALL_CONNECTING == 4 && XIAOTAI_UI_CALL_TALKING == 5, "call states");
CHECK(XIAOTAI_UI_RING_TIMEOUT != XIAOTAI_UI_ANSWER_TIMEOUT, "separate deadlines");
CHECK(XIAOTAI_UI_BUSY_REJECT != XIAOTAI_UI_LOCAL_HANGUP, "second call");
CHECK(XIAOTAI_UI_BIND_SAVE_FAILED != XIAOTAI_UI_BOUND &&
      XIAOTAI_UI_DELIVERY_UNKNOWN != XIAOTAI_UI_DELIVERY_CONFIRMED, "storage and delivery");
CHECK(sizeof(xiaotai_ui_request_t) == 16, "copied action");
CHECK(sizeof(((xiaotai_ui_snapshot_t *)0)->call.generation) == 8, "call generation");
CHECK(sizeof(((xiaotai_ui_snapshot_t *)0)->binding.code) == 17, "display code");
CHECK(sizeof(((xiaotai_ui_contact_t *)0)->name) == 65, "contact name");
CHECK(sizeof(&xiaotai_ui_post) > 0, "local post");
CHECK(sizeof(&xiaotai_ui_post_external) > 0, "external post");
CHECK(sizeof(&xiaotai_ui_snapshot) > 0, "snapshot");
CHECK(sizeof(&xiaotai_ui_contact) > 0, "contact");

/* Conflicting types or missing C linkage must fail in a standalone unit. */
#ifdef __cplusplus
extern "C" {
#endif
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *);
xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *);
xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *);
xiaotai_err_t xiaotai_ui_contact(uint64_t, uint16_t, xiaotai_ui_contact_t *);
#ifdef __cplusplus
}
#endif
