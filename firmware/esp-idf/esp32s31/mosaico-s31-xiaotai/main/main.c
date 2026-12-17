// SPDX-License-Identifier: MIT
/* ESP32-S31 Mosaico, 3.0 basic build: keeps the boot contract of an application
 * installed by the board's own system (boot_contract.h), brings up the board
 * table through the hardware abstraction, checks it against the product's
 * needs, starts the framework with the desk sample and runs its fixed
 * self-test (the same script as the Windows sample). Everything goes to the
 * console. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/ai_chat.h"
#include "xiaotai/at_diag.h"
#include "xiaotai/bridge.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/framework.h"
#include "xiaotai/intercom.h"
#include "xiaotai/hal.h"
#include "xiaotai/needs.h"
#include "xiaotai/port/console.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"
#if XIAOTAI_S31_TIRTC
#include "xiaotai/rtc_tirtc.h"
#endif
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

#if XIAOTAI_S31_TIRTC
/* The optional TiRTC build (XIAOTAI_TIRTC_DIR, README.md): asks the linked
 * official package for its version and runs TiRtcInit(), the jitter-buffer
 * call and TiRtcUninit() through the backend. No device id, no server, no
 * connection. Returns the number of failed steps. */
static unsigned tirtc_check(void)
{
    static const char *const jitter[] = {"not tried", "on", "failed", "absent in this package"};
    xiaotai_rtc_tirtc_probe_t probe;
    const xiaotai_err_t err = xiaotai_rtc_tirtc_probe(&probe);
    printf("tirtc check: probe 0x%x, version %s, init %d, jitter buffer %s (%d); no start, no server, no call\n",
           (unsigned)err, probe.version ? probe.version : "?", probe.init_detail, jitter[probe.jitter],
           probe.jitter_detail);
    return err == XIAOTAI_OK ? 0U : 1U;
}
#endif

/* One line of the field diagnostics console, as one record on the console. */
static void console_line(void *ctx, const char *text, size_t length)
{
    (void)ctx;
    char record[XIAOTAI_AT_DIAG_OUT_MAX + 2];
    if (length > XIAOTAI_AT_DIAG_OUT_MAX) return;
    memcpy(record, text, length);
    record[length] = '\n';
    (void)xiaotai_console_write(record, length + 1U);
}

/* After the self-tests the main task stays on the console as the read-only
 * field diagnostics console (common/at, xiaotai/at_diag.h), the same as the
 * P4 board's: AT+VERSION, AT+STATUS, AT+MEM (one stage: up to here) and
 * AT+HAL. It never returns; nothing it answers changes the device. */
static void field_console(const char *revision)
{
    xiaotai_mem_stats_t internal;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &internal);
    (void)xiaotai_at_diag_mem_stage("self-test", internal.minimum_free);
    const xiaotai_desk_console_diag_t diag = {
        .version = XIAOTAI_FIRMWARE_VERSION, .build = XIAOTAI_FIRMWARE_BUILD, .board = XIAOTAI_BOARD_ID,
        .hw_rev = revision, .needs = PRODUCT_NEEDS, .present = xiaotai_hal_needs(), .write = console_line,
    };
    const xiaotai_err_t configured = xiaotai_desk_console_diag(&diag);
    fflush(stdout);
    const xiaotai_err_t opened = configured == XIAOTAI_OK ? xiaotai_console_open(NULL) : configured;
    printf("field console 0x%x: AT | AT+HELP | AT+VERSION | AT+STATUS | AT+MEM | AT+HAL\n", (unsigned)opened);
    if (opened != XIAOTAI_OK) return;
    char data[64];
    for (;;) {
        const size_t n = xiaotai_console_read(data, sizeof data, 1000U);
        if (n) xiaotai_at_diag_feed(data, n);
    }
}

void app_main(void)
{
    printf("xiaotai 3.0 basic: %s\n", XIAOTAI_BOARD_TITLE);
    printf("manifest: product %s on board %s, tier %s, needs 0x%08X\n", XIAOTAI_PRODUCT_ID, XIAOTAI_BOARD_ID,
           XIAOTAI_PRODUCT_TIER_NAME, (unsigned)XIAOTAI_PRODUCT_NEEDS_MASK);
    /* The AI chat's interaction, chosen from the generated needs. */
    const xiaotai_ai_chat_interaction_t chat = xiaotai_ai_chat_interaction(XIAOTAI_PRODUCT_NEEDS_MASK);
    printf("ai chat: %s (profile %s, product %s), %s\n", chat.name, chat.profile, XIAOTAI_PRODUCT_INTERACTION,
           chat.start);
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

    /* The call module answers the desk's calls over the loopback RTC backend;
     * the signalling bridge runs in process with the sample contacts, its
     * device profile carrying this build's version (PROJECT_VER). */
    xiaotai_firmware_t firmware;
    xiaotai_firmware(&firmware);
    const xiaotai_bridge_config_t bridge = {
        .send = xiaotai_desk_console_publish, .version = firmware.version, .chip = firmware.chip,
        .board = XIAOTAI_BOARD_ID, .hw_rev = identity.revision, .family = "xiaotai",
    };
    const xiaotai_module_t *modules[] = {xiaotai_call_module(), xiaotai_ai_chat_module(), xiaotai_intercom_module(),
                                         xiaotai_desk_module(xiaotai_desk_console_say, NULL), xiaotai_bridge_module()};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 5, .reserve_owner_terminal = true};
    if (xiaotai_bridge_configure(&bridge) != XIAOTAI_OK || xiaotai_desk_console_contacts() != XIAOTAI_OK ||
        xiaotai_desk_use_loopback() != XIAOTAI_OK || xiaotai_framework_start(&config) != XIAOTAI_OK ||
        xiaotai_desk_console_init(line, NULL) != XIAOTAI_OK) {
        printf("framework start failed\n");
        return;
    }
    const unsigned passed = xiaotai_desk_console_selftest();
    printf("xiaotai 3.0 basic self-test: %u/%u\n", passed, (unsigned)XIAOTAI_DESK_CONSOLE_STEPS);
    const unsigned signalled = xiaotai_desk_console_signal_selftest();
    printf("xiaotai 3.0 signalling self-test: %u/%u (firmware %s)\n", signalled,
           (unsigned)XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS, firmware.version ? firmware.version : "?");
    const unsigned roomed = xiaotai_desk_console_room_selftest();
    printf("xiaotai 3.0 intercom self-test: %u/%u\n", roomed, (unsigned)XIAOTAI_DESK_CONSOLE_ROOM_STEPS);
#if XIAOTAI_S31_TIRTC
    printf("tirtc check: %u failures\n", tirtc_check());
#endif
    field_console(identity.revision);
}
