// SPDX-License-Identifier: MIT
/* The desk business as one unit for a desktop front end
 * (xiaotai/desk_assembly.h). Outside core/bridge/src/ like
 * core/cloud/assembly/live_start.c: the bridge is the top of this stack, so
 * the desk never links back to it, and the bare-metal probes of src/ stay
 * as they are. */
#include "xiaotai/desk_assembly.h"

#include "xiaotai/ai_chat.h"
#include "xiaotai/bridge.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_status.h"
#include "xiaotai/framework.h"
#include "xiaotai/intercom.h"

xiaotai_err_t xiaotai_desk_assembly_start(const xiaotai_app_info_t *info,
                                          const xiaotai_desk_front_t *front,
                                          xiaotai_desk_chat_entry_t *chat)
{
    if (!info || !info->board_title || !front || !front->say || !front->publish || !chat)
        return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_bridge_config_t bridge = {
        .send = front->publish, .ctx = front->ctx, .version = info->version, .chip = info->chip,
        .board = info->board, .hw_rev = info->board_revision, .family = "xiaotai",
    };
    xiaotai_err_t err = xiaotai_bridge_configure(&bridge);
    if (err != XIAOTAI_OK) return err;
    /* Static: the framework keeps this pointer after this returns. */
    static const xiaotai_module_t *modules[5];
    modules[0] = xiaotai_call_module();
    modules[1] = xiaotai_ai_chat_module();
    modules[2] = xiaotai_intercom_module();
    modules[3] = xiaotai_desk_module(front->say, front->ctx);
    modules[4] = xiaotai_bridge_module();
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 5, .reserve_owner_terminal = true};
    err = xiaotai_desk_use_loopback();
    if (err == XIAOTAI_OK) err = xiaotai_framework_start(&config);
    if (err != XIAOTAI_OK) return err;
    (void)xiaotai_desk_report_board(info->board_title); /* only a label on the status panel */
    const xiaotai_ai_chat_interaction_t entry = xiaotai_ai_chat_interaction(info->needs);
    *chat = (xiaotai_desk_chat_entry_t){.name = entry.name, .profile = entry.profile, .start = entry.start};
    return XIAOTAI_OK;
}
