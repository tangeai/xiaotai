// SPDX-License-Identifier: MIT
/* Start-up of the Linux (POSIX) desktop sample. It only hands the generated
 * product and board facts to the application (xiaotai_app_run_console(),
 * app/desk_console/assembly/desk_app.c, shared with the Windows sample), which
 * runs on the host port (port/host: POSIX threads, memory storage).
 * tools/run_linux_sample.py builds it with the system C compiler and checks
 * the fixed script; it is also the starting point for a new platform: what
 * runs here needs only the functions listed in port/contract.json. */
#include "xiaotai/app_start.h"
#include "xiaotai/needs.h"
#include "xiaotai_product_config.h" /* generated from manifest/ by tools/generate_3_0_config.py */

_Static_assert(XIAOTAI_PRODUCT_NEEDS == XIAOTAI_PRODUCT_NEEDS_MASK, "generated needs disagree with xiaotai/needs.h");

int main(void)
{
    const xiaotai_app_info_t info = {
        .heading = "小钛 3.0 Linux 命令行样例",
        .product = XIAOTAI_PRODUCT_ID,
        .tier = XIAOTAI_PRODUCT_TIER_NAME,
        .interaction = XIAOTAI_PRODUCT_INTERACTION,
        .board = XIAOTAI_BOARD_ID,
        .board_title = XIAOTAI_BOARD_TITLE,
        .board_revision = XIAOTAI_BOARD_REVISION,
        .chip = XIAOTAI_BOARD_TARGET,
        .version = XIAOTAI_FIRMWARE_VERSION,
        .build = XIAOTAI_FIRMWARE_BUILD,
        .needs = XIAOTAI_PRODUCT_NEEDS_MASK,
    };
    return xiaotai_app_run_console(&info);
}
