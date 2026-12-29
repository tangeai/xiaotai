// SPDX-License-Identifier: MIT
#include "xiaotai/live_types.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/net.h"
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
CHECK(offsetof(xiaotai_ui_snapshot_t, net_fault) + 1 == sizeof(xiaotai_ui_snapshot_t),
      "last reserved byte of v3");

int main(void)
{
    static xiaotai_live_network_t link;
    static xiaotai_ui_snapshot_t ui;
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
