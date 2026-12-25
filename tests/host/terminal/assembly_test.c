// SPDX-License-Identifier: MIT
#include "assembly.h"
#include "xiaotai/app_start.h"
#include "xiaotai/ui_surface.h"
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

static bool active;
bool xiaotai_framework_active(void) { return active; }
xiaotai_err_t xiaotai_hal_live_prepare(uint32_t *needs, xiaotai_live_display_t *out)
{
    *out = (xiaotai_live_display_t){.declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT};
    record('A');
    *needs = 14;
    return failure == 'A' ? 78 : 0;
}

int xiaotai_live_device_recover(void) { record('R'); return failure == 'R' ? 75 : 0; }
static int set_backlight(void *ctx, uint8_t value)
{
    assert(ctx == &used && value == 70);
    record('D');
    return 0;
}
int xiaotai_live_surface_open(xiaotai_ui_surface_t *out)
{
    record('O');
    *out = (xiaotai_ui_surface_t){.ctx=&used, .ops.set_backlight=set_backlight};
    return failure == 'O' ? -1 : 0;
}
void xiaotai_live_surface_close(void) { record('C'); }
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
int app_ui_start(const xiaotai_ui_surface_t *surface, const xiaotai_live_display_t *input)
{
    assert(surface->ctx == &used && input->declared_keys == XIAOTAI_LIVE_KEY_CAPS_EXPLICIT);
    record('U');
    return failure == 'U' ? 1 : 0;
}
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
    active = true;
    expect(&o, 0, 78, "");
    active = false;
    expect(&o, 0, 0, "ARBOULTDVTluCb");
    expect(&o, 'O', 0, "ARBOLTTlb");
    expect(&o, 'A', 78, "A");
    expect(&o, 'R', 75, "AR");
    expect(&o, 'B', 78, "ARB");
    expect(&o, 'U', 0, "ARBOUCLTTlb");
    expect(&o, 'L', 75, "ARBOULuCb");
    expect(&o, 'b', 75, "ARBOULTDVTluCb");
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
