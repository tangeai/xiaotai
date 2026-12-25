// SPDX-License-Identifier: MIT
#include "assembly.h"
#include "xiaotai/app_start.h"
#include "xiaotai/companion_assembly.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static char events[32];
static size_t used;
static char failure;
static unsigned polls;

static void record(char step)
{
    assert(used + 1 < sizeof(events));
    events[used++] = step;
    events[used] = 0;
}

int xt_device_prepare(uint32_t *needs)
{
    record('A');
    *needs = 14;
    return failure == 'A' ? 78 : 0;
}

int xt_device_recover(void) { record('R'); return failure == 'R' ? 75 : 0; }
void xt_device_brightness(uint8_t value) { assert(value == 70); record('D'); }
int companion_start(const xiaotai_entry_options_t *o, const char *url, uint32_t needs)
{
    assert(o && needs == 14 && !url);
    record('B');
    return failure == 'B' ? 78 : 0;
}

bool companion_poll(uint8_t *brightness)
{
    record('T');
    *brightness = 70;
    return polls++ == 0;
}

int companion_stop(void) { record('b'); return failure == 'b' ? 75 : 0; }
int app_ui_start(void) { record('U'); return failure == 'U' ? 1 : 0; }
unsigned app_ui_tick(void) { record('V'); return 1; }
void app_ui_stop(void) { record('u'); }
static bool quit(void) { return false; }
int xt_console_request(const char *s, long pid, char *out, size_t size)
{
    (void)s; (void)pid; (void)out; (void)size;
    return 0;
}
static int listen_local(xiaotai_entry_command_t callback)
{
    assert(callback == xt_console_request);
    record('L');
    return failure == 'L' ? 75 : 0;
}
static void stop_local(void) { record('l'); }

static void expect(xiaotai_entry_options_t *o, char fail, int status, const char *order)
{
    failure = fail;
    used = polls = 0;
    assert(xt_companion_run(o) == status);
    assert(!strcmp(events, order));
}

int main(void)
{
    xiaotai_entry_options_t o = {.quit=quit, .listen=listen_local, .disconnect=stop_local};
    assert(xt_companion_run(NULL) == 78);
    expect(&o, 0, 0, "ARBULTDVTlub");
    expect(&o, 'A', 78, "A");
    expect(&o, 'R', 75, "AR");
    expect(&o, 'B', 78, "ARB");
    expect(&o, 'U', 0, "ARBULTTlb");
    expect(&o, 'L', 75, "ARBULub");
    expect(&o, 'b', 75, "ARBULTDVTlub");
    o.offline = true;
    expect(&o, 0, 0, "ABLTTlb");
    o.offline = false;
    o.probe = true;
    expect(&o, 0, 0, "ABb");
    o.probe = false;
    o.recover = true;
    expect(&o, 0, 0, "R");
    puts("runtime: live entry, probe, recovery, offline mode and rollback passed");
    return 0;
}
