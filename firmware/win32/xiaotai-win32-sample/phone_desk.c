// SPDX-License-Identifier: MIT
/* Smallest 3.0 sample on Windows: on one business task, an AI conversation and
 * an incoming call share the microphone and give way by priority. It uses only
 * the public framework (common/framework) and port (port/include) headers;
 * tools/run_win_sample.py builds it against port/host + port/win32 and checks
 * a fixed script. Commands on stdin: ai | ring | answer | hangup | wait | quit. */
#include <stdio.h>
#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"

#ifdef _WIN32
__declspec(dllimport) int __stdcall SetConsoleOutputCP(unsigned code_page);
#endif

#define RING_TIMEOUT_MS 2000
#define WAIT_COMMAND_MS 2300

static uint32_t s_ai, s_call, s_timer;
static bool s_ringing;
static xiaotai_signal_t s_done;

static void say(const char *text)
{
    printf("  [主任务] %s\n", text);
    fflush(stdout);
}

static void revoked(uint32_t id, xiaotai_revoke_t why, void *ctx)
{
    (void)why;
    (void)ctx;
    if (id == s_ai) {
        s_ai = 0;
        say("AI 对话被来电打断，已收回麦克风");
    }
}

static void ai(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    static const xiaotai_activity_t activity = {
        .name = "ai", .resources = XIAOTAI_RESOURCE_AUDIO_IN, .revoked = revoked};
    if (s_ai) {
        say("AI 已经在听");
        return;
    }
    say(xiaotai_activity_begin(&activity, &s_ai) == XIAOTAI_OK ? "AI 开始听你说"
                                                                : "通话占着设备，AI 进不来（BUSY）");
}

static void end_call(const char *text)
{
    if (s_timer) xiaotai_timer_cancel(s_timer);
    s_timer = 0;
    if (s_call) xiaotai_activity_end(s_call);
    s_call = 0;
    s_ringing = false;
    say(text);
}

static void ring_timeout(void *ctx)
{
    (void)ctx;
    s_timer = 0;
    if (s_ringing) end_call("响铃超时，来电自动结束");
}

static void ring(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    static const xiaotai_activity_t activity = {
        .name = "call", .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT, .revoked = revoked};
    if (xiaotai_activity_begin(&activity, &s_call) != XIAOTAI_OK) {
        say("已有通话，第二路来电回忙音");
        return;
    }
    s_ringing = true;
    (void)xiaotai_timer_start(RING_TIMEOUT_MS, ring_timeout, NULL, &s_timer);
    say("来电响铃");
}

static void answer(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    if (!s_ringing) {
        say("没有来电可接");
        return;
    }
    xiaotai_timer_cancel(s_timer);
    s_timer = 0;
    s_ringing = false;
    say("已接听，通话中");
}

static void hangup(const xiaotai_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    if (s_call) {
        end_call("已挂断，设备空闲");
    } else {
        say("没有通话");
    }
}

static xiaotai_err_t desk_init(void)
{
    xiaotai_err_t err;
    if ((err = xiaotai_intent_handle("desk.ai", ai, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.ring", ring, NULL)) != XIAOTAI_OK) return err;
    if ((err = xiaotai_intent_handle("desk.answer", answer, NULL)) != XIAOTAI_OK) return err;
    return xiaotai_intent_handle("desk.hangup", hangup, NULL);
}

static void done(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&s_done);
}

int main(void)
{
#ifdef _WIN32
    SetConsoleOutputCP(65001);
#endif
    static const xiaotai_priority_t ranks[] = {{"ai", 1}, {"call", 3}, {0}};
    static const xiaotai_module_t desk = {.name = "desk", .init = desk_init, .activities = ranks};
    const xiaotai_module_t *modules[] = {&desk};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 1};
    if (xiaotai_signal_init(&s_done) != XIAOTAI_OK || xiaotai_framework_start(&config) != XIAOTAI_OK) {
        puts("启动失败");
        return 1;
    }
    puts("小钛 3.0 命令行样例：ai | ring | answer | hangup | wait | quit");
    char line[64], intent[80];
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        printf("> %s\n", line);
        if (!strcmp(line, "quit")) break;
        if (!strcmp(line, "wait")) {
            xiaotai_delay_ms(WAIT_COMMAND_MS);
            continue;
        }
        snprintf(intent, sizeof intent, "desk.%s", line);
        if (xiaotai_intent_post(intent, NULL) != XIAOTAI_OK) {
            puts("  不认识的命令");
            continue;
        }
        /* Wait until the business task has handled the intent before reading the next line. */
        if (xiaotai_run(done, NULL) == XIAOTAI_OK) xiaotai_signal_take(&s_done, 2000);
    }
    xiaotai_framework_reset();
    puts("已退出");
    return 0;
}
