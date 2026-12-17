// SPDX-License-Identifier: MIT
/* Smallest 3.0 sample on Windows: the desk business (core/desk) with its text
 * front end (app/desk_console) on the public framework and port. On one
 * business task, an AI conversation and a phone-like call (core/call, over the
 * loopback RTC backend of net/rtc) share the microphone: a call while the AI
 * (core/ai_chat) speaks waits as a notice, rejecting keeps the AI and answering
 * pauses it; the
 * talking call carries PCMA 8 kHz audio (core/media) through the loopback.
 * tools/run_win_sample.py builds it against port/host + port/win32 and checks
 * a fixed script; the boards run the same script at boot. Commands on stdin:
 * ai | speak | ring | answer | reject | hangup | media | wait | key | touch <x> <y> | status |
 * mqtt <json> | online | contacts | bridge | AT+VERSION | AT+STATUS | AT+MEM |
 * AT+HAL | quit; key, touch and status drive the live status the boards draw
 * on their screens, mqtt, online, contacts and bridge the signalling chain
 * (core/bridge, core/contacts) in process, the AT lines the read-only field
 * diagnostics (common/at). */
#include <stdio.h>
#include <string.h>

#include "xiaotai/ai_chat.h"
#include "xiaotai/bridge.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/desk_status.h"
#include "xiaotai/framework.h"
#include "xiaotai/intercom.h"
#include "xiaotai/needs.h"
#include "xiaotai_product_config.h" /* generated from manifest/ by tools/generate_3_0_config.py */

_Static_assert(XIAOTAI_PRODUCT_NEEDS == XIAOTAI_PRODUCT_NEEDS_MASK, "generated needs disagree with xiaotai/needs.h");

#ifdef _WIN32
__declspec(dllimport) int __stdcall SetConsoleOutputCP(unsigned code_page);
#endif

static void print_line(const char *line, void *ctx)
{
    (void)ctx;
    puts(line);
    fflush(stdout);
}

int main(void)
{
#ifdef _WIN32
    SetConsoleOutputCP(65001);
#endif
    /* The signalling bridge (core/bridge) in process: what it sends is printed
     * ("  [发布] ..."), the device profile carries the build's version from
     * the repository's VERSION and the virtual board's revision. */
    const xiaotai_bridge_config_t bridge = {
        .send = xiaotai_desk_console_publish, .version = XIAOTAI_FIRMWARE_VERSION, .chip = XIAOTAI_BOARD_TARGET,
        .board = XIAOTAI_BOARD_ID, .hw_rev = XIAOTAI_BOARD_REVISION, .family = "xiaotai",
    };
    const xiaotai_module_t *modules[] = {xiaotai_call_module(), xiaotai_ai_chat_module(), xiaotai_intercom_module(),
                                         xiaotai_desk_module(xiaotai_desk_console_say, NULL), xiaotai_bridge_module()};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 5, .reserve_owner_terminal = true};
    if (xiaotai_bridge_configure(&bridge) != XIAOTAI_OK || xiaotai_desk_console_contacts() != XIAOTAI_OK) {
        puts("启动失败：信令桥或联系人");
        return 1;
    }
    if (xiaotai_desk_use_loopback() != XIAOTAI_OK || xiaotai_framework_start(&config) != XIAOTAI_OK || xiaotai_desk_console_init(print_line, NULL) != XIAOTAI_OK) {
        puts("启动失败");
        return 1;
    }
    /* Read-only field diagnostics (common/at): lines that start with AT. The
     * virtual board has no parts to probe; its manifest satisfies the
     * product's needs (the generator checks that). One memory stage: the
     * lowest internal free RAM up to here. */
    const xiaotai_desk_console_diag_t diag = {
        .version = XIAOTAI_FIRMWARE_VERSION, .build = XIAOTAI_FIRMWARE_BUILD, .board = XIAOTAI_BOARD_ID,
        .hw_rev = XIAOTAI_BOARD_REVISION, .needs = XIAOTAI_PRODUCT_NEEDS_MASK, .present = XIAOTAI_PRODUCT_NEEDS_MASK,
    };
    xiaotai_mem_stats_t internal;
    xiaotai_mem_stats(XIAOTAI_MEM_INTERNAL, &internal);
    if (xiaotai_desk_console_diag(&diag) != XIAOTAI_OK ||
        xiaotai_at_diag_mem_stage("framework start", internal.minimum_free) != XIAOTAI_OK) {
        puts("启动失败：诊断控制台");
        return 1;
    }
    (void)xiaotai_desk_report_board(XIAOTAI_BOARD_TITLE);
    printf("manifest: product %s on board %s, tier %s, needs 0x%08X\n", XIAOTAI_PRODUCT_ID, XIAOTAI_BOARD_ID,
           XIAOTAI_PRODUCT_TIER_NAME, (unsigned)XIAOTAI_PRODUCT_NEEDS_MASK);
    printf("firmware: %s (build %u), board revision %s\n", XIAOTAI_FIRMWARE_VERSION, (unsigned)XIAOTAI_FIRMWARE_BUILD,
           XIAOTAI_BOARD_REVISION);
    /* The AI chat's interaction, chosen from the generated needs. */
    const xiaotai_ai_chat_interaction_t chat = xiaotai_ai_chat_interaction(XIAOTAI_PRODUCT_NEEDS_MASK);
    printf("ai chat: %s (profile %s, product %s), %s\n", chat.name, chat.profile, XIAOTAI_PRODUCT_INTERACTION,
           chat.start);
    puts("小钛 3.0 命令行样例：ai | speak | ring | answer | reject | hangup | media | wait | frame JSON帧 | key | "
         "touch X Y | status | mqtt JSON帧 | online | contacts | bridge | AT+VERSION | AT+STATUS | AT+MEM | "
         "AT+HAL | quit");
    static char line[XIAOTAI_DESK_CONSOLE_LINE_MAX + 3];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        printf("> %s\n", line);
        if (!strcmp(line, "quit")) break;
        if (!xiaotai_desk_console_run(line)) puts("  不认识的命令");
    }
    xiaotai_framework_reset();
    puts("已退出");
    return 0;
}
