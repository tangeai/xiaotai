// SPDX-License-Identifier: MIT
#include "xiaotai/app_start.h"
#include "xiaotai/port/log.h"
#include "xiaotai/terminal/terminal_assembly.h"
#include "xiaotai/terminal/terminal.h"
#include "xiaotai_product_config.h"

void xiaotai_app_start(const char *url, void (*boot)(void))
{
    /* Discovery and identity remain in the provisioned device services. */
    (void)url;
    if (boot) boot();
    xiaotai_err_t err = xiaotai_terminal_launch();
    if (err != XIAOTAI_OK) {
        XIAOTAI_LOGE("terminal", "startup failed (%d)", err);
        return;
    }
    XIAOTAI_LOGI("terminal", "%s %s %s", XIAOTAI_FIRMWARE_VERSION,
                 XIAOTAI_BOARD_ID, XIAOTAI_PRODUCT_ID);
    xiaotai_terminal_run_services();
}
