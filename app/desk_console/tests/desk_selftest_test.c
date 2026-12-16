// SPDX-License-Identifier: MIT
/* The boot self-test the boards run, on the host: all steps pass, and an
 * unknown command is refused without reaching the business task. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"

static unsigned s_lines;

static void count(const char *line, void *ctx)
{
    (void)ctx;
    ++s_lines;
    puts(line);
}

int main(void)
{
    const xiaotai_module_t *modules[] = {xiaotai_desk_module(xiaotai_desk_console_say, NULL)};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1};
    assert(xiaotai_framework_start(&config) == XIAOTAI_OK);
    assert(xiaotai_desk_console_init(count, NULL) == XIAOTAI_OK);
    assert(!xiaotai_desk_console_run("dial"));
    assert(!xiaotai_desk_console_run(""));
    assert(!xiaotai_desk_console_run(NULL));
    assert(s_lines == 0);
    assert(xiaotai_desk_console_selftest() == XIAOTAI_DESK_CONSOLE_STEPS);
    xiaotai_framework_reset();
    puts("desk_selftest: ok");
    return 0;
}
