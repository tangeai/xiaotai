// SPDX-License-Identifier: MIT
/* Waveshare ESP32-P4 3.5" board (chip revision 3.x), 3.0 basic build: brings
 * up the board table through the hardware abstraction, checks it against the
 * product's needs, starts the framework with the desk sample and runs its
 * fixed self-test (the same script as the Windows sample and the ESP32-S31
 * build). Everything goes to the console on UART0. */
#include <inttypes.h>
#include <stdio.h>

#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/framework.h"
#include "xiaotai/hal.h"
#include "xiaotai/needs.h"

/* products/waveshare-p4-basic: ai_talk on a touch screen with voice. */
#define PRODUCT_NEEDS (XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH)

static void line(const char *text, void *ctx)
{
    (void)ctx;
    printf("%s\n", text);
}

static void report_line(void *ctx, const char *text) { line(text, ctx); }

void app_main(void)
{
    printf("xiaotai 3.0 basic: Waveshare ESP32-P4\n");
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

    const xiaotai_module_t *modules[] = {xiaotai_desk_module(xiaotai_desk_console_say, NULL)};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1};
    if (xiaotai_framework_start(&config) != XIAOTAI_OK || xiaotai_desk_console_init(line, NULL) != XIAOTAI_OK) {
        printf("framework start failed\n");
        return;
    }
    const unsigned passed = xiaotai_desk_console_selftest();
    printf("xiaotai 3.0 basic self-test: %u/%u\n", passed, (unsigned)XIAOTAI_DESK_CONSOLE_STEPS);
}
