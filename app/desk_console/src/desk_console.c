// SPDX-License-Identifier: MIT
#include "xiaotai/desk_console.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"

#define HANDLED_WAIT_MS 2000U

static xiaotai_signal_t s_done;
static xiaotai_desk_console_write_fn s_write;
static void *s_write_ctx;
/* What the desk said since the last command, for the self-test. */
static char s_heard[256];

static const struct {
    const char *command, *expected;
} k_script[XIAOTAI_DESK_CONSOLE_STEPS] = {
    {"ai", "AI 开始听你说"},  {"ring", "来电响铃"},         {"ai", "BUSY"},
    {"ring", "忙音"},          {"answer", "通话中"},          {"hangup", "设备空闲"},
    {"ai", "AI 开始听你说"},  {"ring", "AI 对话被来电打断"}, {"wait", "响铃超时"},
    {"answer", "没有来电可接"},
};

static void write_line(const char *line)
{
    if (s_write) s_write(line, s_write_ctx);
}

static void done(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&s_done);
}

xiaotai_err_t xiaotai_desk_console_init(xiaotai_desk_console_write_fn write, void *ctx)
{
    s_write = write;
    s_write_ctx = ctx;
    return xiaotai_signal_init(&s_done);
}

void xiaotai_desk_console_say(const char *text, void *ctx)
{
    (void)ctx;
    char line[160];
    snprintf(line, sizeof line, "  [主任务] %s", text);
    write_line(line);
    const size_t used = strlen(s_heard);
    snprintf(s_heard + used, sizeof s_heard - used, "%s\n", text);
}

bool xiaotai_desk_console_run(const char *line)
{
    if (!line) return false;
    if (!strcmp(line, "wait")) {
        xiaotai_delay_ms(XIAOTAI_DESK_CONSOLE_WAIT_MS);
    } else {
        static const char *const known[] = {"ai", "ring", "answer", "hangup"};
        bool found = false;
        for (size_t i = 0; i < sizeof known / sizeof known[0]; ++i) found = found || !strcmp(line, known[i]);
        char intent[24];
        if (!found || snprintf(intent, sizeof intent, "desk.%s", line) >= (int)sizeof intent) return false;
        if (xiaotai_intent_post(intent, NULL) != XIAOTAI_OK) return false;
    }
    /* Return once the business task has handled everything queued so far. */
    if (xiaotai_run(done, NULL) == XIAOTAI_OK) (void)xiaotai_signal_take(&s_done, HANDLED_WAIT_MS);
    return true;
}

unsigned xiaotai_desk_console_selftest(void)
{
    unsigned passed = 0;
    char line[160];
    for (unsigned i = 0; i < XIAOTAI_DESK_CONSOLE_STEPS; ++i) {
        snprintf(line, sizeof line, "> %s", k_script[i].command);
        write_line(line);
        s_heard[0] = 0;
        const bool ran = xiaotai_desk_console_run(k_script[i].command);
        const bool ok = ran && strstr(s_heard, k_script[i].expected) != NULL;
        passed += ok;
        snprintf(line, sizeof line, "  第 %2u 步 %-6s 期望「%s」：%s", i + 1, k_script[i].command,
                 k_script[i].expected, ok ? "通过" : "不符");
        write_line(line);
    }
    snprintf(line, sizeof line, "%s：%u/%u 步符合预期", passed == XIAOTAI_DESK_CONSOLE_STEPS ? "PASS" : "FAIL", passed,
             XIAOTAI_DESK_CONSOLE_STEPS);
    write_line(line);
    return passed;
}
