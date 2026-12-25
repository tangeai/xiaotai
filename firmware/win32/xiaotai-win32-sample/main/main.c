// SPDX-License-Identifier: MIT
/* Start-up of the Windows desktop sample. It switches the console to UTF-8 and
 * hands the generated product and board facts to the application
 * (xiaotai_app_run_console(), app/desk_console/assembly/desk_app.c, shared with the
 * Linux sample). tools/run_win_sample.py builds it against port/host +
 * port/win32 and checks a fixed script. */
#include "xiaotai/app_start.h"
#include "xiaotai/needs.h"
#include "xiaotai_product_config.h" /* generated from manifest/ by tools/generate_3_0_config.py */

_Static_assert(XIAOTAI_PRODUCT_NEEDS == XIAOTAI_PRODUCT_NEEDS_MASK, "generated needs disagree with xiaotai/needs.h");

#ifdef _WIN32
__declspec(dllimport) int __stdcall SetConsoleOutputCP(unsigned code_page);
#endif

int main(void)
{
#ifdef _WIN32
    SetConsoleOutputCP(65001);
#endif
    const xiaotai_app_info_t info = {
        .heading = "小钛 3.0 命令行样例",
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
