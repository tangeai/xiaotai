// SPDX-License-Identifier: MIT
/* The boot self-test the boards run, on the host: all steps pass (the media
 * step's frames and level checked from the counters), and an
 * unknown command is refused without reaching the business task; then the
 * signalling script (core/bridge in process, with the sample contacts) passes
 * too. The network engine's events reach the console through the
 * framework's bus. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/ai_chat.h"
#include "xiaotai/bridge.h"
#include "xiaotai/call.h"
#include "xiaotai/desk.h"
#include "xiaotai/desk_console.h"
#include "xiaotai/media.h"
#include "xiaotai/port/os.h"

static unsigned s_lines;
static char s_last[160];

static void count(const char *line, void *ctx)
{
    (void)ctx;
    ++s_lines;
    snprintf(s_last, sizeof s_last, "%s", line);
    puts(line);
    fflush(stdout);
}

static xiaotai_signal_t s_handled;
static void handled(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&s_handled);
}

/* Read on the owner: the call's counters and what the desk heard back. */
static xiaotai_call_status_t s_call;
static xiaotai_desk_heard_t s_heard;
static void read_media(void *ctx)
{
    (void)ctx;
    xiaotai_call_status(&s_call);
    xiaotai_desk_heard(&s_heard);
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
    const xiaotai_module_t *modules[] = {xiaotai_call_module(), xiaotai_ai_chat_module(),
                                         xiaotai_desk_module(xiaotai_desk_console_say, NULL), xiaotai_bridge_module()};
    const xiaotai_framework_config_t config = {.modules = modules, .module_count = 4};
    const xiaotai_bridge_config_t bridge = {.send = xiaotai_desk_console_publish, .version = "3.0.0-rc.2",
                                            .chip = "host", .board = "desk-test", .hw_rev = "v3", .family = "xiaotai"};
    assert(xiaotai_bridge_configure(&bridge) == XIAOTAI_OK);
    assert(xiaotai_desk_console_contacts() == XIAOTAI_OK);
    assert(xiaotai_desk_use_loopback() == XIAOTAI_OK);
    assert(xiaotai_framework_start(&config) == XIAOTAI_OK);
    assert(xiaotai_desk_console_init(count, NULL) == XIAOTAI_OK);
    assert(!xiaotai_desk_console_run("dial"));
    assert(!xiaotai_desk_console_run(""));
    assert(!xiaotai_desk_console_run(NULL));
    assert(s_lines == 0);
    assert(xiaotai_desk_console_selftest() == XIAOTAI_DESK_CONSOLE_STEPS);
    assert(xiaotai_signal_init(&s_handled) == XIAOTAI_OK);

    /* The media step: 25 frames out and back over PCMA 8 kHz, none dropped,
     * the bridge closed with the call; the tone (RMS 5657 at 16 kHz) keeps
     * its level within 3 %. */
    assert(xiaotai_run(read_media, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_handled, 2000));
    assert(s_call.frames_sent == XIAOTAI_DESK_MEDIA_FRAMES && s_call.frames_received == XIAOTAI_DESK_MEDIA_FRAMES);
    assert(s_call.frames_dropped == 0 && s_call.media_opens == 1 && s_call.media_closes == 1);
    assert(s_heard.frames == XIAOTAI_DESK_MEDIA_FRAMES &&
           s_heard.samples == (uint64_t)XIAOTAI_DESK_MEDIA_FRAMES * XIAOTAI_MEDIA_BOARD_FRAME);
    const uint32_t rms = xiaotai_desk_rms(s_heard.energy, s_heard.samples);
    printf("media: %u frames back, RMS %u\n", (unsigned)s_heard.frames, (unsigned)rms);
    assert(rms > 5487 && rms < 5827);
    assert(xiaotai_desk_rms(0, 0) == 0 && xiaotai_desk_rms(4ULL * 1000000ULL, 4) == 1000 &&
           xiaotai_desk_rms(2ULL * 32768ULL * 32768ULL, 2) == 32768);

    /* The signalling script, from where the first one left the desk. */
    assert(xiaotai_desk_console_signal_selftest() == XIAOTAI_DESK_CONSOLE_SIGNAL_STEPS);
    char profile[XIAOTAI_DESK_CONSOLE_LINE_MAX];
    assert(xiaotai_bridge_profile(profile, sizeof profile, NULL) == XIAOTAI_OK);
    assert(strstr(profile, "\"firmware_version\":\"3.0.0\",\"build_number\":2"));

    /* Up, the same address again (said once), down, down again (said once), a new address. */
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
