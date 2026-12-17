// SPDX-License-Identifier: MIT
/* The boot self-test the boards run, on the host: all steps pass, and an
 * unknown command is refused without reaching the business task. The
 * network engine's events reach the console through the framework's bus. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/port/os.h"

static unsigned s_lines;
static char s_last[160];

static void count(const char *line, void *ctx)
{
    (void)ctx;
    ++s_lines;
    snprintf(s_last, sizeof s_last, "%s", line);
    puts(line);
}

static xiaotai_signal_t s_handled;
static void handled(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&s_handled);
}

/* Emits as the network engine does and waits until the owner handled it. */
static void network(const char *name, int32_t generation)
{
    const xiaotai_args_t args = {.value = generation};
    s_last[0] = 0;
    assert(xiaotai_event_emit(name, &args, NULL, 0) == XIAOTAI_OK);
    assert(xiaotai_run(handled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_handled, 2000));
}

int main(void)
{
    const xiaotai_module_t *modules[] = {xiaotai_call_module(), xiaotai_desk_module(xiaotai_desk_console_say, NULL)};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 2};
    assert(xiaotai_desk_use_loopback() == XIAOTAI_OK);
    assert(xiaotai_framework_start(&config) == XIAOTAI_OK);
    assert(xiaotai_desk_console_init(count, NULL) == XIAOTAI_OK);
    assert(!xiaotai_desk_console_run("dial"));
    assert(!xiaotai_desk_console_run(""));
    assert(!xiaotai_desk_console_run(NULL));
    assert(s_lines == 0);
    assert(xiaotai_desk_console_selftest() == XIAOTAI_DESK_CONSOLE_STEPS);

    /* Up, the same address again (said once), down, down again (said once), a new address. */
    assert(xiaotai_signal_init(&s_handled) == XIAOTAI_OK);
    const unsigned before = s_lines;
    network("net.down", 0);
    assert(!s_last[0]);
    network("net.up", 1);
    assert(strstr(s_last, "网络已连上（第 1 个地址）"));
    network("net.up", 1);
    assert(!s_last[0]);
    network("net.down", 0);
    assert(strstr(s_last, "网络已断开"));
    network("net.down", 0);
    assert(!s_last[0]);
    network("net.up", 2);
    assert(strstr(s_last, "第 2 个地址"));
    assert(s_lines == before + 3);
    xiaotai_framework_reset();
    puts("desk_selftest: ok");
    return 0;
}
