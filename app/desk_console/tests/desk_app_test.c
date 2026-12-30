// SPDX-License-Identifier: MIT
/* The desktop application through its public entry (xiaotai/app_start.h),
 * as a start-up project calls it: one process per case, commands on stdin, the
 * printed text and the exit code checked. The full command script is checked
 * by tools/run_linux_sample.py and tools/run_win_sample.py. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "xiaotai/app_start.h"
#include "xiaotai/at_diag.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/framework.h"
#include "xiaotai/needs.h"
#include "xiaotai/port/os.h"

/* Track only the console's signal, not the framework's own signals. */
static enum { NORMAL, FAIL_INIT, FULL_DIAG } s_case;
static _Thread_local bool s_in_init;
static _Thread_local xiaotai_signal_t *s_signal;
static unsigned s_deinits;

xiaotai_err_t __real_xiaotai_desk_console_init(xiaotai_desk_console_write_fn write, void *ctx);
xiaotai_err_t __wrap_xiaotai_desk_console_init(xiaotai_desk_console_write_fn write, void *ctx)
{
    s_in_init = true;
    xiaotai_err_t err = __real_xiaotai_desk_console_init(write, ctx);
    s_in_init = false;
    return err;
}

xiaotai_err_t __real_xiaotai_signal_init(xiaotai_signal_t *signal);
xiaotai_err_t __wrap_xiaotai_signal_init(xiaotai_signal_t *signal)
{
    if (s_in_init) {
        s_signal = signal;
        if (s_case == FAIL_INIT) return XIAOTAI_FAIL;
    }
    return __real_xiaotai_signal_init(signal);
}

void __real_xiaotai_signal_deinit(xiaotai_signal_t *signal);
void __wrap_xiaotai_signal_deinit(xiaotai_signal_t *signal)
{
    if (signal == s_signal) {
        assert(!xiaotai_framework_active());
        ++s_deinits;
    }
    __real_xiaotai_signal_deinit(signal);
}

static const xiaotai_app_info_t k_info = {
    .heading = "桌面测试", .product = "companion", .tier = "T1", .interaction = "touch-full", .board = "desk-test",
    .board_title = "Desk test", .board_revision = "v3", .chip = "host", .version = "3.0.0-rc.2", .build = 2,
    .needs = XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_AUDIO_OUT | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH,
};
static char s_out[16384];

/* Runs the application in a child with input on stdin; returns its exit code
 * and leaves what it printed in s_out. */
static int run(const xiaotai_app_info_t *info, const char *input)
{
    int in[2], out[2];
    assert(pipe(in) == 0 && pipe(out) == 0);
    fflush(NULL);
    const pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        assert(dup2(in[0], STDIN_FILENO) >= 0 && dup2(out[1], STDOUT_FILENO) >= 0);
        close(in[0]), close(in[1]), close(out[0]), close(out[1]);
        if (s_case == FULL_DIAG) {
            for (unsigned i = 0; i < XIAOTAI_AT_DIAG_STAGES; ++i) {
                char name[16];
                snprintf(name, sizeof name, "stage%u", i);
                assert(xiaotai_at_diag_mem_stage(name, 1) == XIAOTAI_OK);
            }
        }
        const int code = xiaotai_app_run_console(info);
        assert(!xiaotai_framework_active()); /* nothing keeps running behind the caller */
        if (info == &k_info) {
            assert(s_signal && s_deinits == (s_case == FAIL_INIT ? 0U : 1U));
            assert(!xiaotai_desk_console_run("AT+STATUS"));
        }
        exit(code);
    }
    close(in[0]), close(out[1]);
    assert(write(in[1], input, strlen(input)) == (ssize_t)strlen(input)); /* far below a pipe's buffer */
    close(in[1]);
    size_t used = 0;
    for (ssize_t got; (got = read(out[0], s_out + used, sizeof s_out - 1U - used)) > 0;) used += (size_t)got;
    s_out[used] = '\0';
    close(out[0]);
    int status = 0;
    assert(waitpid(child, &status, 0) == child);
    printf("---- exit %d\n%s", WEXITSTATUS(status), s_out);
    assert(WIFEXITED(status));
    return WEXITSTATUS(status);
}

static unsigned times(const char *text)
{
    unsigned count = 0;
    for (const char *at = s_out; (at = strstr(at, text)) != NULL; at += strlen(text)) ++count;
    return count;
}

int main(void)
{
    s_case = FAIL_INIT;
    assert(run(&k_info, "") == 1 && !strcmp(s_out, "启动失败\n"));
    s_case = FULL_DIAG;
    assert(run(&k_info, "") == 1 && !strcmp(s_out, "启动失败：诊断控制台\n"));
    s_case = NORMAL;
    /* The opening lines carry what the start-up project handed over. */
    assert(run(&k_info, "ai\nnope\nAT+VERSION\nquit\nstatus\n") == 0);
    assert(strstr(s_out, "manifest: product companion on board desk-test, tier T1, needs 0x0000001D\n"));
    assert(strstr(s_out, "firmware: 3.0.0-rc.2 (build 2), board revision v3\n"));
    assert(strstr(s_out, "ai chat: touch-screen (profile touch-full, product touch-full), "));
    assert(strstr(s_out, "\n桌面测试：ai | speak | ring | "));
    /* One echo per command; an unknown one is named; quit ends before the rest. */
    assert(strstr(s_out, "> ai\n") && strstr(s_out, "AI 开始听你说"));
    assert(times("  不认识的命令\n") == 1 && strstr(s_out, "> nope\n  不认识的命令\n"));
    assert(strstr(s_out, "+VERSION: version=3.0.0-rc.2 build=2 board=desk-test"));
    assert(strstr(s_out, "> quit\n已退出\n") && !strstr(s_out, "> status"));

    /* The end of the input is a normal end too, also with CR LF lines. */
    assert(run(&k_info, "status\r\n") == 0);
    assert(strstr(s_out, "> status\n") && strstr(s_out, "已退出\n") && !strstr(s_out, "不认识"));
    assert(run(&k_info, "") == 0 && strstr(s_out, "已退出\n") && !strstr(s_out, "> "));

    /* A build without a usable version or without facts does not start. */
    xiaotai_app_info_t bad = k_info;
    bad.version = "next";
    assert(run(&bad, "ai\nquit\n") == 1);
    assert(!strcmp(s_out, "启动失败：信令桥或联系人\n"));
    assert(run(NULL, "quit\n") == 1 && !strcmp(s_out, "启动失败：产品信息不全\n"));
    const char **const strings[] = {&bad.heading, &bad.product, &bad.tier, &bad.interaction, &bad.board,
                                    &bad.board_title, &bad.board_revision, &bad.chip, &bad.version};
    for (size_t i = 0; i < sizeof strings / sizeof strings[0]; ++i) {
        bad = k_info;
        *strings[i] = NULL;
        assert(run(&bad, "quit\n") == 1 && !strcmp(s_out, "启动失败：产品信息不全\n"));
    }
    return 0;
}
