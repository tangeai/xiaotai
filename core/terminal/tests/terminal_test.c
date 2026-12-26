// SPDX-License-Identifier: MIT
/* One real framework owner, independent worker requests. No modem or service account. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai/terminal/terminal.h"
#include "xiaotai/port/os.h"
#include "xiaotai/resource_lease.h"

static xiaotai_signal_t ready, unblock, checked;
static const char *expected_app;
static uint32_t expected_paths;
static atomic_uint won;
static uint32_t quiet;
static void quiesce(void *unused)
{
    (void)unused;
    if (quiet) {
        xiaotai_quiesce_end(quiet);
        quiet = 0;
    } else {
        bool idle = false;
        assert(xiaotai_quiesce_begin("update", &quiet) == XIAOTAI_OK);
        assert(xiaotai_quiesce_check(quiet, &idle) == XIAOTAI_OK && idle);
    }
    xiaotai_signal_give(&checked);
}

static void noop(void *unused) { (void)unused; }

static xiaotai_task_t workers[2];
static xiaotai_signal_t attempts[2], start[2];

static void observe(void *ctx)
{
    (void)ctx;
    assert(xiaotai_terminal_state().paths == expected_paths);
    assert(!strcmp(xiaotai_app_foreground(), expected_app));
    if (expected_paths) {
        xiaotai_lease_request_t r = {.name = "probe", .generation = 8,
            .resources = XIAOTAI_RESOURCE_LINK, .deadline_us = xiaotai_time_us() + 50000};
        xiaotai_lease_key_t key;
        assert(xiaotai_lease_request(&r, &key) == XIAOTAI_ERR_BUSY);
        uint32_t rejected = 0;
        assert(xiaotai_quiesce_begin("busy", &rejected) == XIAOTAI_ERR_BUSY);
        assert(!rejected);
    }
    xiaotai_signal_give(&checked);
}

static void check(uint32_t mask, const char *app)
{
    expected_paths = mask;
    expected_app = app;
    assert(xiaotai_run(observe, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&checked, 2000));
}

static void stall(void *unused)
{
    (void)unused;
    xiaotai_signal_give(&ready);
    assert(xiaotai_signal_take(&unblock, 3000));
}

static void race(void *ctx)
{
    unsigned index = (unsigned)(uintptr_t)ctx;
    assert(xiaotai_signal_take(&start[index], 2000));
    uint32_t id = xiaotai_terminal_open(XT_AUDIO, XT_AI);
    if (id) assert(atomic_exchange(&won, id) == 0);
    xiaotai_signal_give(&attempts[index]);
    xiaotai_task_exit();
}

int main(void)
{
    assert(xiaotai_signal_init(&ready) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&checked) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&unblock) == XIAOTAI_OK);
    assert(!xiaotai_terminal_open(XT_AUDIO, XT_AI));
    assert(xiaotai_terminal_launch() == XIAOTAI_OK);
    assert(xiaotai_terminal_launch() == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_run(quiesce, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&checked, 2000));
    assert(!xiaotai_terminal_open(XT_AUDIO, XT_CALL));
    assert(xiaotai_run(quiesce, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&checked, 2000));
    check(0, "companion");
    assert(!xiaotai_terminal_open(XT_AUDIO, XT_IDLE));
    assert(!xiaotai_terminal_open(XT_PATH_COUNT, XT_AI));
    assert(!xiaotai_terminal_open(XT_VIDEO, XT_AI));
    assert(!xiaotai_terminal_open(XT_CAPTURE, XT_CALL));
    for (int kind = XT_AI; kind <= XT_ROOM; ++kind) {
        uint32_t audio = xiaotai_terminal_open(XT_AUDIO, kind);
        assert(audio);
        check(1u << XT_AUDIO, kind == XT_AI ? "companion" : "voice_intercom");
        assert(!xiaotai_terminal_open(XT_AUDIO, XT_AI));
        assert(!xiaotai_terminal_open(XT_CAPTURE, XT_RECORDER));
        assert(!xiaotai_terminal_close(XT_AUDIO, audio + 1u));
        assert(xiaotai_terminal_close(XT_AUDIO, audio));
        assert(!xiaotai_terminal_close(XT_AUDIO, audio));
        check(0, "companion");
    }
#if XT_TEST_VIDEO
    for (int kind = XT_WECHAT; kind <= XT_LIVE; ++kind) {
        uint32_t video = xiaotai_terminal_open(XT_VIDEO, kind);
        assert(video);
        assert(!xiaotai_terminal_open(XT_AUDIO, XT_AI));
        uint32_t audio = xiaotai_terminal_open(XT_AUDIO, kind);
        assert(audio);
        check((1u << XT_AUDIO) | (1u << XT_VIDEO), "voice_intercom");
        assert(xiaotai_terminal_close(XT_VIDEO, video));
        check(1u << XT_AUDIO, "voice_intercom");
        assert(xiaotai_terminal_close(XT_AUDIO, audio));
    }
    assert(!xiaotai_terminal_open(XT_AUDIO, XT_RECORDER));
    uint32_t capture = xiaotai_terminal_open(XT_CAPTURE, XT_RECORDER);
    assert(capture);
    uint32_t old = xiaotai_terminal_open(XT_AUDIO, XT_RECORDER);
    assert(old && xiaotai_terminal_close(XT_AUDIO, old));
    check(1u << XT_CAPTURE, "recorder");
    assert(!xiaotai_terminal_open(XT_AUDIO, XT_WECHAT));
    assert(!xiaotai_terminal_open(XT_VIDEO, XT_LIVE));
    uint32_t next = xiaotai_terminal_open(XT_AUDIO, XT_RECORDER);
    assert(next && !xiaotai_terminal_close(XT_AUDIO, old));
    assert(xiaotai_terminal_close(XT_CAPTURE, capture));
    assert(!xiaotai_terminal_open(XT_AUDIO, XT_CALL));
    assert(xiaotai_terminal_close(XT_AUDIO, next));
#else
    assert(!xiaotai_terminal_open(XT_VIDEO, XT_WECHAT));
    assert(!xiaotai_terminal_open(XT_CAPTURE, XT_RECORDER));
    assert(!xiaotai_terminal_open(XT_AUDIO, XT_RECORDER));
#endif
    check(0, "companion");
    /* Expired grants must never be resurrected after the worker has returned. */
    assert(xiaotai_run(stall, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&ready, 2000));
    assert(!xiaotai_terminal_open(XT_AUDIO, XT_AI));
    xiaotai_signal_give(&unblock);
    check(0, "companion");
    for (uintptr_t i = 0; i < 2; ++i) {
        assert(xiaotai_signal_init(&attempts[i]) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&start[i]) == XIAOTAI_OK);
        const xiaotai_task_config_t task = {.name = "contender", .entry = race, .arg = (void *)i,
            .core = XIAOTAI_CORE_ANY, .priority = 4, .stack_bytes = 4096, .stack = XIAOTAI_MEM_BULK};
        assert(xiaotai_task_create(&task, &workers[i]) == XIAOTAI_OK);
    }
    for (int i = 0; i < 2; ++i) xiaotai_signal_give(&start[i]);
    for (int i = 0; i < 2; ++i) assert(xiaotai_signal_take(&attempts[i], 2000));
    assert(atomic_load(&won));
    assert(xiaotai_terminal_close(XT_AUDIO, atomic_load(&won)));
    check(0, "companion");
    for (int n = 0; n < 100; ++n) {
        uint32_t id = xiaotai_terminal_open(XT_AUDIO, XT_AI);
        assert(id && xiaotai_terminal_close(XT_AUDIO, id));
    }
    check(0, "companion");
    /* A full queue must not leave a link busy after an asynchronous close. */
    uint32_t busy = xiaotai_terminal_open(XT_AUDIO, XT_CALL);
    assert(busy);
    assert(xiaotai_run(stall, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&ready, 2000));
    unsigned queued = 0;
    while (xiaotai_run(noop, NULL) == XIAOTAI_OK) assert(++queued < 10000);
    assert(queued && xiaotai_terminal_close(XT_AUDIO, busy));
    assert(!xiaotai_terminal_open(XT_AUDIO, XT_AI));
    xiaotai_signal_give(&unblock);
    xiaotai_delay_ms(850);
    check(0, "companion");
    busy = xiaotai_terminal_open(XT_AUDIO, XT_AI);
    assert(busy && xiaotai_terminal_close(XT_AUDIO, busy));
    puts("terminal handoff OK");
    return 0;
}
