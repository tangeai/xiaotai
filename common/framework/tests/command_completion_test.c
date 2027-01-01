// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdatomic.h>
#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stdout, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

static xiaotai_signal_t s_first_waiting, s_first_complete, s_give, s_unblock;
static atomic_bool s_delay_completion;
static unsigned s_called;

void __real_xiaotai_signal_give(xiaotai_signal_t *signal);
void __wrap_xiaotai_signal_give(xiaotai_signal_t *signal)
{
    if (atomic_exchange(&s_delay_completion, false)) {
        CHECK(xiaotai_on_owner());
        __real_xiaotai_signal_give(&s_first_complete);
        CHECK(xiaotai_signal_take(&s_give, 2000));
    }
    __real_xiaotai_signal_give(signal);
}

static xiaotai_err_t handler(int argc, const char *const *argv, const xiaotai_reply_t *out)
{
    CHECK(argc == 2 && xiaotai_on_owner());
    ++s_called;
    if (!strcmp(argv[1], "first")) {
        __real_xiaotai_signal_give(&s_first_waiting);
        CHECK(xiaotai_signal_take(&s_unblock, 2000));
        atomic_store(&s_delay_completion, true);
        return XIAOTAI_ERR_NOT_FOUND;
    }
    CHECK(strcmp(argv[1], "second") == 0);
    out->write(out->ctx, "finished");
    return XIAOTAI_OK;
}

static xiaotai_err_t init(void) { return xiaotai_command_register("AT+FIXTURE", NULL, handler); }

static void reply(void *ctx, const char *text)
{
    CHECK(strcmp(text, "finished") == 0);
    ++*(unsigned *)ctx;
}

static void hold_owner(void *ctx)
{
    CHECK(xiaotai_signal_take(ctx, 2000));
}

static void check_trace(FILE *trace, const char *stage, unsigned stamps)
{
    char line[512], phase[32];
    unsigned posted, entered, returned;
    rewind(trace);
    while (fgets(line, sizeof line, trace)) {
        char *fields = strstr(line, "stage=");
        if (!fields || sscanf(fields, "stage=%31s posted=%u entered=%u returned=%u",
                              phase, &posted, &entered, &returned) != 4 || strcmp(stage, phase)) continue;
        CHECK(posted && !!entered == (stamps >= 2) && !!returned == (stamps >= 3));
        CHECK(!strstr(line, "first"));
        return;
    }
    CHECK(false);
}

int main(void)
{
    CHECK(xiaotai_signal_init(&s_first_waiting) == XIAOTAI_OK);
    CHECK(xiaotai_signal_init(&s_first_complete) == XIAOTAI_OK);
    CHECK(xiaotai_signal_init(&s_give) == XIAOTAI_OK);
    CHECK(xiaotai_signal_init(&s_unblock) == XIAOTAI_OK);
    static const xiaotai_module_t mod = {.name = "fixture", .init = init};
    static const xiaotai_module_t *const modules[] = {&mod};
    CHECK(xiaotai_framework_start(&(xiaotai_framework_config_t){.modules = modules, .module_count = 1}) == XIAOTAI_OK);
    unsigned replies = 0;
    const xiaotai_reply_t out = {.write = reply, .ctx = &replies};
    FILE *trace = tmpfile();
    int saved = dup(STDERR_FILENO);
    CHECK(trace && saved >= 0 && dup2(fileno(trace), STDERR_FILENO) >= 0);
    CHECK(!xiaotai_run(hold_owner, &s_give));
    CHECK(xiaotai_command_run("AT+FIXTURE first", &out, 20) == XIAOTAI_ERR_TIMEOUT);
    __real_xiaotai_signal_give(&s_give);
    CHECK(xiaotai_signal_take(&s_first_waiting, 1000));
    CHECK(xiaotai_command_run("AT+FIXTURE second", &out, 20) == XIAOTAI_ERR_BUSY);
    __real_xiaotai_signal_give(&s_unblock);
    CHECK(xiaotai_signal_take(&s_first_complete, 1000));
    /* First handler returned; the completion is still behind the gate. */
    CHECK(xiaotai_command_run("AT+FIXTURE second", &out, 20) == XIAOTAI_ERR_BUSY);
    __real_xiaotai_signal_give(&s_give);
    CHECK(xiaotai_command_run("AT+FIXTURE second", &out, 1000) == XIAOTAI_OK);
    CHECK(replies == 1 && s_called == 2);
    fflush(stderr);
    CHECK(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    check_trace(trace, "queued", 1);
    check_trace(trace, "handler", 2);
    check_trace(trace, "completion", 3);
    fclose(trace);
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&s_first_waiting);
    xiaotai_signal_deinit(&s_first_complete);
    xiaotai_signal_deinit(&s_give);
    xiaotai_signal_deinit(&s_unblock);
    return 0;
}
