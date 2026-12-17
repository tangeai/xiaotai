// SPDX-License-Identifier: MIT
/* Smallest 3.0 sample on Linux (POSIX): the same desk business (core/desk)
 * and text front end (app/desk_console) as the Windows sample and the boards,
 * on the host port (port/host: POSIX threads, memory storage). On one
 * business task an AI conversation (core/ai_chat) and a phone-like call
 * (core/call, loopback RTC backend of net/rtc, PCMA 8 kHz media of core/media)
 * share the microphone, driven by JSON protocol frames (core/protocol).
 * tools/run_linux_sample.py builds it with the system C compiler and checks
 * the fixed script; it is also the starting point for a new platform: what
 * runs here needs only the functions listed in port/contract.json. Commands on
 * stdin: ai | speak | ring | answer | reject | hangup | media | wait |
 * frame <json> | key | touch <x> <y> | status | quit. */
#include <stdio.h>
#include <string.h>

#include "xiaotai/ai_chat.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/desk_status.h"
#include "xiaotai/framework.h"
#include "xiaotai/needs.h"
#include "xiaotai_product_config.h" /* generated from manifest/ by tools/generate_3_0_config.py */

_Static_assert(XIAOTAI_PRODUCT_NEEDS == XIAOTAI_PRODUCT_NEEDS_MASK, "generated needs disagree with xiaotai/needs.h");

static void print_line(const char *line, void *ctx)
{
    (void)ctx;
    puts(line);
    fflush(stdout);
}

int main(void)
{
    const xiaotai_module_t *modules[] = {xiaotai_call_module(), xiaotai_ai_chat_module(),
                                         xiaotai_desk_module(xiaotai_desk_console_say, NULL)};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 3, .reserve_owner_terminal = true};
    if (xiaotai_desk_use_loopback() != XIAOTAI_OK || xiaotai_framework_start(&config) != XIAOTAI_OK ||
        xiaotai_desk_console_init(print_line, NULL) != XIAOTAI_OK) {
        puts("启动失败");
        return 1;
    }
    (void)xiaotai_desk_report_board(XIAOTAI_BOARD_TITLE);
    printf("manifest: product %s on board %s, tier %s, needs 0x%08X\n", XIAOTAI_PRODUCT_ID, XIAOTAI_BOARD_ID,
           XIAOTAI_PRODUCT_TIER_NAME, (unsigned)XIAOTAI_PRODUCT_NEEDS_MASK);
    const xiaotai_ai_chat_interaction_t chat = xiaotai_ai_chat_interaction(XIAOTAI_PRODUCT_NEEDS_MASK);
    printf("ai chat: %s (profile %s, product %s), %s\n", chat.name, chat.profile, XIAOTAI_PRODUCT_INTERACTION,
           chat.start);
    puts("小钛 3.0 Linux 命令行样例：ai | speak | ring | answer | reject | hangup | media | wait | frame JSON帧 | "
         "key | touch X Y | status | quit");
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
