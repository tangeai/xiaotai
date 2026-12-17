// SPDX-License-Identifier: MIT
/* Smallest 3.0 sample on Windows: the desk business (core/desk) with its text
 * front end (app/desk_console) on the public framework and port. On one
 * business task, an AI conversation and an incoming call share the microphone
 * and give way by priority. tools/run_win_sample.py builds it against
 * port/host + port/win32 and checks a fixed script; the boards run the same
 * script at boot. Commands on stdin: ai | ring | answer | hangup | wait |
 * key | touch <x> <y> | status | quit; the last three drive the live status
 * the boards draw on their screens. */
#include <stdio.h>
#include <string.h>

#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/desk_status.h"
#include "xiaotai/framework.h"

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
    const xiaotai_module_t *modules[] = {xiaotai_desk_module(xiaotai_desk_console_say, NULL)};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1};
    if (xiaotai_framework_start(&config) != XIAOTAI_OK || xiaotai_desk_console_init(print_line, NULL) != XIAOTAI_OK) {
        puts("启动失败");
        return 1;
    }
    (void)xiaotai_desk_report_board("Windows sample");
    puts("小钛 3.0 命令行样例：ai | ring | answer | hangup | wait | key | touch X Y | status | quit");
    char line[64];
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
