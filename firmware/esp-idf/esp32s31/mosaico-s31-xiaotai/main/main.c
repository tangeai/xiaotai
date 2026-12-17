// SPDX-License-Identifier: MIT
/* ESP32-S31 Mosaico, 3.0 basic build: keeps the boot contract of an application
 * installed by the board's own system (boot_contract.h), brings up the board
 * table through the hardware abstraction, checks it against the product's
 * needs, starts the framework with the desk sample and runs its fixed
 * self-test (the same script as the Windows sample). Everything goes to the
 * console. */
#include <inttypes.h>
#include <stdio.h>

#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal.h"
#include "xiaotai/needs.h"
#include "boot_contract.h"
#include "xiaotai_product_config.h"

/* What the product needs comes from generated/xiaotai_product_config.h, which
 * tools/generate_3_0_config.py writes from the board and product manifests. */
#define PRODUCT_NEEDS XIAOTAI_PRODUCT_NEEDS
_Static_assert(PRODUCT_NEEDS == XIAOTAI_PRODUCT_NEEDS_MASK, "generated needs disagree with xiaotai/needs.h");

static void line(const char *text, void *ctx)
{
    (void)ctx;
    printf("%s\n", text);
}

static void report_line(void *ctx, const char *text) { line(text, ctx); }

void app_main(void)
{
    printf("xiaotai 3.0 basic: %s\n", XIAOTAI_BOARD_TITLE);
    printf("manifest: product %s on board %s, tier %s, needs 0x%08X\n", XIAOTAI_PRODUCT_ID, XIAOTAI_BOARD_ID,
           XIAOTAI_PRODUCT_TIER_NAME, (unsigned)XIAOTAI_PRODUCT_NEEDS_MASK);
    const xiaotai_err_t contract = boot_contract_start();
    if (contract != XIAOTAI_OK) printf("boot contract: start 0x%x\n", (unsigned)contract);
    const xiaotai_err_t hal = xiaotai_hal_init();
    xiaotai_board_identity_t identity;
    xiaotai_hal_identity(&identity);
    printf("hal init 0x%x: %s rev %s (%s, %s)\n", (unsigned)hal, identity.model, identity.revision,
           identity.profile_model, identity.profile_chip);
    xiaotai_hal_report(report_line, NULL);
    uint32_t missing = 0;
    const xiaotai_err_t need = xiaotai_hal_require(PRODUCT_NEEDS, &missing);
    printf("product needs 0x%" PRIx32 ": %s, missing 0x%" PRIx32 "\n", (uint32_t)PRODUCT_NEEDS,
           need == XIAOTAI_OK ? "met" : "not met", missing);

    /* The call module answers the desk's calls over the loopback RTC backend. */
    const xiaotai_module_t *modules[] = {xiaotai_call_module(), xiaotai_desk_module(xiaotai_desk_console_say, NULL)};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 2, .reserve_owner_terminal = true};
    if (xiaotai_desk_use_loopback() != XIAOTAI_OK || xiaotai_framework_start(&config) != XIAOTAI_OK || xiaotai_desk_console_init(line, NULL) != XIAOTAI_OK) {
        printf("framework start failed\n");
        return;
    }
    const unsigned passed = xiaotai_desk_console_selftest();
    printf("xiaotai 3.0 basic self-test: %u/%u\n", passed, (unsigned)XIAOTAI_DESK_CONSOLE_STEPS);
}
