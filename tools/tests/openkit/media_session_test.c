// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/terminal.h"
#include "audio_device.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static uint32_t held[XT_PATH_COUNT], serial;
static unsigned returned[XT_PATH_COUNT], attempts;
static xiaotai_terminal_actor_t expected;
static demo_audio_return_fn notify;
static bool failed, refused;

uint32_t xiaotai_terminal_open(xiaotai_terminal_path_t path, xiaotai_terminal_actor_t actor)
{
    assert(actor == expected);
    if (refused || held[path]) return 0;
    return held[path] = ++serial;
}

bool xiaotai_terminal_close(xiaotai_terminal_path_t path, uint32_t ticket)
{
    assert(ticket);
    if (ticket != held[path]) return false;
    held[path] = 0;
    ++returned[path];
    return true;
}

int demo_audio_claim(demo_ai_audio_owner_e owner, demo_ai_audio_lease_t *lease,
                     uint32_t ticket, demo_audio_return_fn done)
{
    assert(done && ticket && ticket == held[XT_AUDIO]);
    ++attempts;
    if (failed) return -17;
    notify = done;
    *lease = (demo_ai_audio_lease_t){owner, ticket};
    return 0;
}

#if TIRTC_RECORDER
static uint32_t retiring;
void demo_ai_audio_retry_recorder(void)
{
    if (retiring) {
        notify(retiring);
        retiring = 0;
    }
}

static bool claim(uint32_t id)
{
    assert(id && id == held[XT_CAPTURE]);
    return !failed;
}

static uint32_t release(void)
{
    return held[XT_CAPTURE];
}

static void recorder(void)
{
    expected = XT_RECORDER;
    failed = true;
    assert(!xiaotai_terminal_capture_claim(claim));
    assert(returned[XT_CAPTURE] == 1 && !held[XT_CAPTURE]);
    failed = false;
    assert(xiaotai_terminal_capture_claim(claim));
    demo_ai_audio_lease_t lease;
    assert(!demo_ai_audio_acquire(DEMO_AI_AUDIO_OWNER_RECORDER, &lease));
    retiring = lease.generation;
    xiaotai_terminal_capture_return(release);
    assert(returned[XT_CAPTURE] == 2 && !held[XT_CAPTURE]);
    expected = XT_CALL;
    assert(!demo_ai_audio_acquire(DEMO_AI_AUDIO_OWNER_DEVICE, &lease));
    assert(!retiring && held[XT_AUDIO] == lease.generation);
    notify(lease.generation);
}

static int frame;
static xiaotai_terminal_actor_t next(void *job)
{
    assert(job == &frame && !held[XT_VIDEO]);
    refused = frame == 1;
    return expected = frame == 2 ? XT_LIVE : XT_WECHAT;
}

static void process(void *job, bool granted)
{
    assert(job == &frame && granted == !refused);
    assert((held[XT_VIDEO] != 0) == granted);
    assert(returned[XT_VIDEO] == (unsigned)(frame != 0));
}

static void retire(void *job)
{
    assert(job == &frame && !held[XT_VIDEO]);
    assert(returned[XT_VIDEO] == (frame == 2 ? 2u : 1u));
    if (++frame == 3) {
        puts("video worker returned after media drain");
        exit(EXIT_SUCCESS);
    }
}
#endif

int main(void)
{
    static const xiaotai_terminal_actor_t actors[] = {
        XT_IDLE, XT_AI, XT_WECHAT, XT_CALL, XT_LIVE, XT_ROOM,
    };
    demo_ai_audio_lease_t lease;
    assert(demo_ai_audio_acquire(DEMO_AI_AUDIO_OWNER_NONE, &lease) == -30);
    assert(demo_ai_audio_acquire(DEMO_AI_AUDIO_OWNER_AI, NULL) == -30);
    assert(!attempts && !serial);
    expected = XT_AI;
    failed = true;
    assert(demo_ai_audio_acquire(DEMO_AI_AUDIO_OWNER_AI, &lease) == -17);
    assert(returned[XT_AUDIO] == 1 && !held[XT_AUDIO]);
    failed = false;
    uint32_t previous = 0;
    for (unsigned i = 1; i < sizeof(actors) / sizeof(*actors); ++i) {
        expected = actors[i];
        assert(!demo_ai_audio_acquire((demo_ai_audio_owner_e)i, &lease));
        assert(attempts == i + 1 && held[XT_AUDIO] == lease.generation);
        assert(demo_ai_audio_acquire((demo_ai_audio_owner_e)i, &lease) == -31);
        if (previous) notify(previous);
        assert(attempts == i + 1 && held[XT_AUDIO] == lease.generation);
        notify(previous = lease.generation);
        assert(!held[XT_AUDIO] && returned[XT_AUDIO] == i + 1);
    }
    puts("audio ownership and stale return OK");
#if TIRTC_RECORDER
    recorder();
    const xt_video_ops_t ops = {next, process, retire};
    xiaotai_terminal_video_run(&ops, &frame);
    return EXIT_FAILURE;
#else
    return EXIT_SUCCESS;
#endif
}
