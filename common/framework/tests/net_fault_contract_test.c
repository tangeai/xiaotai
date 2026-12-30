// SPDX-License-Identifier: MIT
/* Covers network faults, the xiaotai_ui_snapshot_t v3 reserve and AI start error codes. */
#include "xiaotai/live_types.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/net.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

#ifdef __cplusplus
#define CHECK static_assert
#else
#define CHECK _Static_assert
#endif

#define CHECK_FAULT(name, code) \
    CHECK(XIAOTAI_LIVE_NET_FAULT_##name == (code) && XIAOTAI_NET_FAULT_##name == (code), #name)
CHECK_FAULT(NONE, 0);
CHECK_FAULT(NO_LINK, 1);
CHECK_FAULT(UNSUPPORTED, 2);
CHECK_FAULT(BAD_IMAGE, 3);
CHECK_FAULT(INTERRUPTED, 4);
CHECK_FAULT(POWER_CYCLE, 5);
CHECK_FAULT(START, 6);
CHECK_FAULT(ERROR, 7);

CHECK(offsetof(xiaotai_live_network_t, net_fault) == 90, "network tail padding");
/* The two AI bytes share the v3 reserve immediately before net_fault. */
#define CHECK_AI_START_ERROR(name, code) CHECK(XIAOTAI_UI_AI_START_ERROR_##name == (code), #name)
CHECK_AI_START_ERROR(NONE, 0);
CHECK_AI_START_ERROR(NO_MEMORY, 1);
CHECK_AI_START_ERROR(CONNECT, 2);
CHECK_AI_START_ERROR(TIMEOUT, 3);
CHECK_AI_START_ERROR(MEDIA, 4);
CHECK_AI_START_ERROR(RESOURCE, 5);
CHECK_AI_START_ERROR(OTHER, 6);
CHECK_AI_START_ERROR(OFFLINE, 7);

CHECK(sizeof(xiaotai_ui_snapshot_t) == 584, "v3 snapshot size");
CHECK(sizeof(((xiaotai_ui_snapshot_t *)0)->ai_start_error) == 1, "AI start error byte");
CHECK(sizeof(((xiaotai_ui_snapshot_t *)0)->ai_start_error_seq) == 1, "AI start sequence byte");
CHECK(offsetof(xiaotai_ui_snapshot_t, ai_start_error) == 579, "v3 AI start error");
CHECK(offsetof(xiaotai_ui_snapshot_t, ai_start_error_seq) == 580, "v3 AI start error sequence");
CHECK(offsetof(xiaotai_ui_snapshot_t, reserved_v3) == 581, "v3 remaining reserve");
CHECK(sizeof(((xiaotai_ui_snapshot_t *)0)->reserved_v3) == 2, "v3 reserved bytes");
CHECK(offsetof(xiaotai_ui_snapshot_t, net_fault) + 1 == sizeof(xiaotai_ui_snapshot_t),
      "last reserved byte of v3");

int main(void)
{
    static xiaotai_live_network_t link;
    static xiaotai_ui_snapshot_t ui;
    assert(ui.ai_start_error == XIAOTAI_UI_AI_START_ERROR_NONE && ui.ai_start_error_seq == 0);
    assert(link.net_fault == XIAOTAI_LIVE_NET_FAULT_NONE);
    assert(ui.net_fault == XIAOTAI_LIVE_NET_FAULT_NONE);

    link.provisioning = XIAOTAI_UI_SETUP_WAITING;
    link.net_fault = XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED;
    ui.net_fault = link.net_fault;
    link.net_fault = XIAOTAI_LIVE_NET_FAULT_NO_LINK;
    assert(ui.net_fault == XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED);
    assert(link.net_fault == XIAOTAI_LIVE_NET_FAULT_NO_LINK);
    assert(link.provisioning == XIAOTAI_UI_SETUP_WAITING);
    assert(ui.provisioning == XIAOTAI_UI_SETUP_OFF && !ui.online);
    return 0;
}
